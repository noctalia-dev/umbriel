#!/usr/bin/env bash
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/color_lib.sh"

color_fixture 0 1.8 lut
color_config "color_profile = \"$PROFILE\"
sdr_gamut = \"srgb\""
if ! color_fields_are "$PROFILE" srgb true false; then
  echo "display LUT did not stage: $("$UMBRIEL" color --json)"
  exit 1
fi

color_probe profile-lut v1 probe
if ! jq -se --argjson size "$(wc -c < "$PROFILE")" '
  ([.[] | select(.event == "description" and .source == "output")] | last) as $o
  | ([.[] | select(.event == "description" and .source == "preferred")] | last) as $p
  | $o.tf == 0 and $o.tf_power == 0 and $o.primaries == 0 and $o.icc_size == $size
    and $p.tf == 9 and $p.primaries == 1 and $p.icc_size == 0
' "$INFO_LOG" > /dev/null; then
  echo "unexpected output or preferred description: $(cat "$INFO_LOG")"
  exit 1
fi
cmp "$PROFILE" "$DUMP.output.0"

assert_pixel() {
  local want=$1 actual
  actual=$(color_sample_center)
  if ! color_pixels_close "$actual" "$want"; then
    echo "expected [$want], captured [$actual]"
    exit 1
  fi
}

# Reference values from LittleCMS with relative colorimetric intent and
# black-point compensation, rounded to 8-bit RGB.
color_start_client lut untagged output-desc
color_fill FF101010
assert_pixel "16 16 15"
color_fill FFE12864
assert_pixel "197 56 86"
color_fill FFFF0000
assert_pixel "229 48 23"
color_fill FF807060
assert_pixel "108 97 83"
printf 'tag\n' >&"$CLIENT_FD"
await_lines "$CLIENT_LOG" '{"event":"snapshot","label":"tag"' 1
"$UMBRIEL" settle > /dev/null
assert_pixel "131 116 99"

CALIBRATED="$RUNTIME/calibrated.icc"
write_icc_matrix_profile "$CALIBRATED" 0 1.8 lut vcgt > /dev/null
color_config "color_profile = \"$CALIBRATED\"
sdr_gamut = \"srgb\""
"$UMBRIEL" color --json | jq -e --arg profile "$CALIBRATED" '
  .outputs[0] | .color_profile_resolved == $profile and .vcgt_staged
' > /dev/null

# The ramp multiplies the LUT's output by (0.75, 0.625, 0.5).
# The calibration changes scanout values while the captured description still
# describes the same panel colorimetry.
assert_pixel "98 73 50"
printf 'unset\n' >&"$CLIENT_FD"
await_lines "$CLIENT_LOG" '{"event":"snapshot","label":"unset"' 1
"$UMBRIEL" settle > /dev/null
assert_pixel "81 61 42"

color_config "color_profile = \"$CALIBRATED\"
sdr_gamut = \"native\""
color_fields_are "$CALIBRATED" native false false
"$UMBRIEL" color --json | jq -e '.outputs[0].vcgt_staged == false' > /dev/null
assert_pixel "128 112 96"
