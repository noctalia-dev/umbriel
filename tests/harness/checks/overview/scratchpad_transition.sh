#!/usr/bin/env bash
# Opening overview hides a visible scratchpad with its ordinary fade, drawn above the overview instead of under it. An
# opening swipe that is abandoned hands the pad back, focused.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/overview-scratchpad-transition-client.log"
readonly BEFORE="$UMBRIEL_RUNTIME_DIR/overview-scratchpad-transition-before.png"
readonly EARLY="$UMBRIEL_RUNTIME_DIR/overview-scratchpad-transition-early.png"
readonly SETTLED="$UMBRIEL_RUNTIME_DIR/overview-scratchpad-transition-settled.png"

sample_rgb() {
  local image=$1 x=$2 y=$3
  "$UMBRIEL_PIXEL_PROBE" "$image" mean "20x20+$((x - 10))+$((y - 10))"
}

assert_blue() {
  local label=$1 image=$2 red green blue
  read -r red green blue <<< "$(sample_rgb "$image" 640 360)"
  if ((blue < 100 || blue < red + 40)); then
    echo "$label scratchpad window is not visible: red=$red green=$green blue=$blue"
    return 1
  fi
}

assert_dimmed() {
  local label=$1 image=$2 x=$3 y=$4 red green blue
  read -r red green blue <<< "$(sample_rgb "$image" "$x" "$y")"
  if ((red > 200)); then
    echo "$label lost the scratchpad backdrop: red=$red green=$green blue=$blue"
    return 1
  fi
}

assert_white() {
  local label=$1 image=$2 x=$3 y=$4 red green blue
  read -r red green blue <<< "$(sample_rgb "$image" "$x" "$y")"
  if ((red < 240 || green < 240 || blue < 240)); then
    echo "$label retained the scratchpad transition: red=$red green=$green blue=$blue"
    return 1
  fi
}

wait_for_empty_workspace() {
  local workspace=
  for _ in $(seq 60); do
    workspace=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "overview-scratchpad-transition") | .workspace')
    [[ -z $workspace ]] && return 0
    sleep 0.1
  done
  echo "scratchpad window retained workspace '$workspace': $("$UMBRIEL" windows --json)"
  return 1
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[animation.windows_in]
enabled = false

[animation.overview]
enabled = false

[animation.scratchpad]
enabled = true
duration_ms = 5000
curve = "linear"
dim = 0.5
blur = false

[colors]
backdrop = "#FFFFFFFF"

[colors.overview]
background_tint = "#00000000"
workspace_background = "#00000000"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.blur]
enabled = false

[overview]
background_blur = false
shortcuts = false

[input.touchpad.gestures.four_finger]
up = "overview"

[[window_rule]]
match.title = "^overview-scratchpad-transition$"
default_floating = true
default_floating_size_px = { width = 420, height = 260 }
default_position = { x = 430, y = 230, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

"$CLIENT" overview-scratchpad-transition 420 260 > "$CLIENT_LOG" 2>&1 &
for _ in $(seq 60); do
  grep -q '^mapped$' "$CLIENT_LOG" && break
  sleep 0.1
done
if ! grep -q '^mapped$' "$CLIENT_LOG"; then
  echo "scratchpad transition client never mapped: $(cat "$CLIENT_LOG")"
  exit 1
fi

"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
wait_for_empty_workspace
"$UMBRIEL" msg scratchpad-toggle > /dev/null
sleep 0.1
grim "$BEFORE"
assert_blue before-overview "$BEFORE"

sed -i '0,/^enabled = false$/s//enabled = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
sleep 0.1
grim "$EARLY"

sed -i '0,/^enabled = true$/s//enabled = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
grim "$SETTLED"
assert_white settled-window "$SETTLED" 640 360
assert_white settled-backdrop "$SETTLED" 40 40
assert_blue overview-fading "$EARLY"
assert_dimmed overview-fading-backdrop "$EARLY" 40 40

"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" msg scratchpad-toggle > /dev/null
"$UMBRIEL" swipe-test begin 1000 4 > /dev/null
"$UMBRIEL" swipe-test update 1010 0 -40 > /dev/null
"$UMBRIEL" swipe-test update 1020 0 -120 > /dev/null
"$UMBRIEL" swipe-test end 1030 1 > /dev/null
"$UMBRIEL" settle > /dev/null
if ! "$UMBRIEL" windows --json | jq -e '.[] | select(.title == "overview-scratchpad-transition") | .visible and .active' \
  > /dev/null; then
  echo "an abandoned opening swipe did not hand the pad back focused: $("$UMBRIEL" windows --json)"
  exit 1
fi

echo "overview entry faded the scratchpad out above the overview, and an abandoned swipe handed it back"
