#!/usr/bin/env bash
# harness: outputs=1
# Reproduces interactive screenshot interruption behaviour across animations, touchpad swipes,
# overview states, pointer grabs, and the window switcher. Runs every scenario and reports a summary.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly BTN_LEFT=272
readonly KEY_ESC=1
readonly KEY_ENTER=28

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"

[animation]
enabled = true
[animation.windows_in]
enabled = false
[animation.windows_out]
enabled = false
[animation.windows_move]
enabled = false
[animation.workspaces]
duration_ms = 500

[overview]
background_blur = false
shortcuts = false
zoom = 0.5

[screenshot]
freeze_screen = true
confirm_region = true
copy_to_clipboard = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Two tiled columns on workspace 1 and one window on workspace 2 give both horizontal scroll
# and vertical workspace switch real travel.
FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" ws1-a 640 720 > "$UMBRIEL_RUNTIME_DIR/ws1-a.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/ws1-a.log" mapped 1
await_window ws1-a
FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" ws1-b 640 720 > "$UMBRIEL_RUNTIME_DIR/ws1-b.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/ws1-b.log" mapped 1
await_window ws1-b

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle > /dev/null
FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" ws2-a 640 720 > "$UMBRIEL_RUNTIME_DIR/ws2-a.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/ws2-a.log" mapped 1
await_window ws2-a

"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" move 320 360

CURRENT_MODE="frozen"
SWIPE_MS=1000
PASS_COUNT=0
FAIL_COUNT=0
declare -a FAILED_SCENARIOS=()

advance_ms() {
  local delta=${1:-100}
  SWIPE_MS=$((SWIPE_MS + delta))
}

record_pass() {
  PASS_COUNT=$((PASS_COUNT + 1))
  echo "PASS $1"
}

record_fail() {
  local label=$1 reason=$2
  FAIL_COUNT=$((FAIL_COUNT + 1))
  FAILED_SCENARIOS+=("$label: $reason")
  echo "FAIL $label ($reason)"
}

set_freeze_mode() {
  local mode=$1
  if [[ $CURRENT_MODE == "$mode" ]]; then
    return 0
  fi
  local freeze_val=true
  [[ $mode == "live" ]] && freeze_val=false
  "$UMBRIEL" config set screenshot.freeze_screen "$freeze_val" > /dev/null
  CURRENT_MODE="$mode"
}

await_image() {
  local path=$1 tries size
  for ((tries = 0; tries < 200; tries++)); do
    [[ -f $path ]] && break
    sleep 0.02
  done
  [[ -f $path ]] || return 1
  size=$("$UMBRIEL_PIXEL_PROBE" "$path" size 2>/dev/null || true)
  [[ $size == "300x200" ]] || return 1
}

try_region_capture() {
  local label=$1 expect=$2 mode=$3
  local img="$UMBRIEL_RUNTIME_DIR/${label}.png"
  local out rc
  rm -f "$img" "$img.part"
  set_freeze_mode "$mode"

  if out=$("$UMBRIEL" msg screenshot-region --pipe "cat > '$img.part' && mv '$img.part' '$img'" 2>&1); then
    rc=0
  else
    rc=$?
  fi

  if [[ $expect == "allow" ]]; then
    if (( rc != 0 )); then
      record_fail "$label" "expected allow (exit 0), got exit $rc: $out"
      return 1
    fi
    "$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" \
      move 200 150 press "$BTN_LEFT" move 500 350 release "$BTN_LEFT" tap "$KEY_ENTER"
    if ! await_image "$img"; then
      "$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" tap "$KEY_ESC"
      record_fail "$label" "capture accepted but image missing or empty: $img"
      return 1
    fi
    record_pass "$label"
    return 0
  fi

  # expect == reject
  if (( rc == 0 )); then
    "$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" tap "$KEY_ESC"
    record_fail "$label" "expected reject (non-zero), got exit 0"
    return 1
  fi
  if [[ $out != *"cannot select during another grab"* ]]; then
    record_fail "$label" "expected 'cannot select during another grab', got: $out"
    return 1
  fi
  if [[ -e $img || -e $img.part ]]; then
    record_fail "$label" "rejected capture still created output file"
    return 1
  fi
  record_pass "$label"
  return 0
}

verify_followup() {
  local label=$1
  try_region_capture "$label" allow frozen || true
}

reset_to_ws1() {
  "$UMBRIEL" msg workspace-switch --index 1 > /dev/null
  "$UMBRIEL" msg column-focus-first > /dev/null
  "$UMBRIEL" settle > /dev/null
  "$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" move 320 360
}

# S1: Keybind/IPC workspace switch animation in flight (baseline control).
set_freeze_mode frozen
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" clock-advance 100
try_region_capture S1_keybind_anim_frozen allow frozen || true
"$UMBRIEL" clock-resume
reset_to_ws1

# S2: 3-finger horizontal column scroll held (frozen).
set_freeze_mode frozen
advance_ms 1000
"$UMBRIEL" swipe-test begin "$SWIPE_MS" > /dev/null
advance_ms 100
"$UMBRIEL" swipe-test update "$SWIPE_MS" -150 0 > /dev/null
try_region_capture S2_touchpad_scroll_frozen allow frozen || true
advance_ms 100
"$UMBRIEL" swipe-test end "$SWIPE_MS" 1 > /dev/null
"$UMBRIEL" settle > /dev/null
verify_followup S2_followup
reset_to_ws1

# S3: 3-finger horizontal column scroll held (live).
set_freeze_mode live
advance_ms 1000
"$UMBRIEL" swipe-test begin "$SWIPE_MS" > /dev/null
advance_ms 100
"$UMBRIEL" swipe-test update "$SWIPE_MS" -150 0 > /dev/null
try_region_capture S3_touchpad_scroll_live allow live || true
advance_ms 100
"$UMBRIEL" swipe-test end "$SWIPE_MS" 1 > /dev/null
"$UMBRIEL" settle > /dev/null
verify_followup S3_followup
reset_to_ws1

# S4: 3-finger vertical workspace switch held (frozen).
set_freeze_mode frozen
advance_ms 1000
"$UMBRIEL" swipe-test begin "$SWIPE_MS" > /dev/null
advance_ms 100
"$UMBRIEL" swipe-test update "$SWIPE_MS" 0 -150 --json | jq -e '.progress != 0' > /dev/null
try_region_capture S4_touchpad_switch_frozen allow frozen || true
"$UMBRIEL" settle > /dev/null
advance_ms 100
if ! "$UMBRIEL" swipe-test update "$SWIPE_MS" 0 0 --json | jq -e '.progress == 0' > /dev/null; then
  record_fail S4_touchpad_switch_settled "workspace slide did not settle on screenshot-region start"
fi
advance_ms 100
"$UMBRIEL" swipe-test end "$SWIPE_MS" 1 > /dev/null
"$UMBRIEL" settle > /dev/null
reset_to_ws1

# S5: 3-finger vertical workspace switch held (live).
set_freeze_mode live
advance_ms 1000
"$UMBRIEL" swipe-test begin "$SWIPE_MS" > /dev/null
advance_ms 100
"$UMBRIEL" swipe-test update "$SWIPE_MS" 0 -150 --json | jq -e '.progress != 0' > /dev/null
try_region_capture S5_touchpad_switch_live allow live || true
"$UMBRIEL" settle > /dev/null
advance_ms 100
if ! "$UMBRIEL" swipe-test update "$SWIPE_MS" 0 0 --json | jq -e '.progress == 0' > /dev/null; then
  record_fail S5_touchpad_switch_settled "workspace slide did not settle on screenshot-region start"
fi
advance_ms 100
"$UMBRIEL" swipe-test end "$SWIPE_MS" 1 > /dev/null
"$UMBRIEL" settle > /dev/null
reset_to_ws1

# S6: Overview idle (frozen).
set_freeze_mode frozen
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
try_region_capture S6_overview_idle_frozen allow frozen || true
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null

# S7: Overview idle (live).
set_freeze_mode live
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
try_region_capture S7_overview_idle_live allow live || true
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null

# S8: 4-finger overview swipe held (frozen).
set_freeze_mode frozen
advance_ms 1000
"$UMBRIEL" swipe-test begin "$SWIPE_MS" 4 > /dev/null
advance_ms 100
"$UMBRIEL" swipe-test update "$SWIPE_MS" 0 -120 > /dev/null
try_region_capture S8_touchpad_overview_swipe_frozen allow frozen || true
advance_ms 100
"$UMBRIEL" swipe-test end "$SWIPE_MS" 1 > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null

# S9: Active MoveGrab held (reject), then follow-up capture.
set_freeze_mode frozen
pointer_hold "$OUTPUT_W" "$OUTPUT_H" \
  move 300 300 mod logo press "$BTN_LEFT" move 360 320
try_region_capture S9_move_grab_reject reject frozen || true
pointer_release
"$UMBRIEL" settle > /dev/null
verify_followup S9_followup
reset_to_ws1

# S10: Active Overview card drag held (reject).
set_freeze_mode frozen
windows=$("$UMBRIEL" windows --json)
start_x=$(jq -r '.[] | select(.title == "ws1-a") | (.x + .w / 2 | round)' <<< "$windows")
start_y=$(jq -r '.[] | select(.title == "ws1-a") | (.y + .h / 2 | round)' <<< "$windows")
press_x=$((320 + start_x / 2))
press_y=$((180 + start_y / 2))
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
pointer_hold "$OUTPUT_W" "$OUTPUT_H" \
  move "$press_x" "$press_y" press "$BTN_LEFT" move $((press_x + 30)) "$press_y"
try_region_capture S10_overview_card_drag_reject reject frozen || true
pointer_release
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null

# S11: Window switcher open (reject).
set_freeze_mode frozen
"$UMBRIEL" msg window-switcher-open > /dev/null
"$UMBRIEL" settle > /dev/null
try_region_capture S11_window_switcher_reject reject frozen || true
"$UMBRIEL" msg window-switcher-close > /dev/null
"$UMBRIEL" settle > /dev/null

echo "--- summary: ${PASS_COUNT} passed, ${FAIL_COUNT} failed ---"
if (( FAIL_COUNT > 0 )); then
  for entry in "${FAILED_SCENARIOS[@]}"; do
    echo "FAILED: $entry"
  done
  exit 1
fi
