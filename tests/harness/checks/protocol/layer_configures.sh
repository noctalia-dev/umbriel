#!/usr/bin/env bash
# An unchanged layer size needs one configure, even across another layer's layout, an ACK without a commit, or a move.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly PANEL="$UMBRIEL_RUNTIME_DIR/panel.log"
readonly OTHER="$UMBRIEL_RUNTIME_DIR/other.log"
readonly EVENTS="$UMBRIEL_RUNTIME_DIR/layers.jsonl"
readonly OUTPUT_EVENTS="$UMBRIEL_RUNTIME_DIR/outputs.jsonl"
printf '\n[animation]\nenabled = false\n' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
# Let the one-time 500 ms direct-scanout settle timer and any paced reload event drain before subscribing.
sleep 0.6 # real time: outlast DirectScanoutTracker::kSettleMs so startup does not emit a mid-test outputs event
"$UMBRIEL" event-pacing-hold off > /dev/null
"$UMBRIEL" event-pacing-hold off > /dev/null
"$UMBRIEL" subscribe layers > "$EVENTS" &
"$UMBRIEL" subscribe outputs > "$OUTPUT_EVENTS" &
await_outputs_y() {
  local expected=$1
  for _ in $(seq 60); do
    if jq -es --argjson y "$expected" 'length > 0 and last.data[0].usable_area.y == $y' "$OUTPUT_EVENTS" > /dev/null 2>&1; then
      "$UMBRIEL" event-pacing-hold off > /dev/null
      return 0
    fi
    sleep 0.025
  done
  echo "timed out waiting for outputs usable_area.y == $expected: $(< "$OUTPUT_EVENTS")"
  return 1
}
await_outputs_y 0

mkfifo "$UMBRIEL_RUNTIME_DIR/panel" "$UMBRIEL_RUNTIME_DIR/other"
exec {panel}<> "$UMBRIEL_RUNTIME_DIR/panel"
exec {other}<> "$UMBRIEL_RUNTIME_DIR/other"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 40 log-configures hold-configures <&"$panel" > "$PANEL" 2>&1 &
await_lines "$PANEL" 'configured-size=1280x40$' 1 0.025

panel_command() {
  printf '%s\n' "$*" >&"$panel"
  await_lines "$PANEL" "done $2" 1 0.025
}

expect_count() {
  panel_command sync "$1"
  if [[ $(events "$PANEL" configured-size=) != "$2" ]]; then
    echo "$1: expected $2 panel configures: $(< "$PANEL")"
    exit 1
  fi
}

# Mapping a sibling forces arrangement before the first ACK. Moving it does so again between ACK and commit.
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 bottom-layer log-configures <&"$other" > "$OTHER" 2>&1 &
await_lines "$OTHER" ready 1 0.025
expect_count outstanding 1
panel_command ack initial
printf 'margins shifted 5 0 0 0\n' >&"$other"
await_lines "$OTHER" 'done shifted' 1 0.025
expect_count acknowledged 1
panel_command draw mapped
await_outputs_y 40
panel_command on-demand keyboard
await_keyboard_event() {
  for _ in $(seq 60); do
    if jq -es 'last.data | any(.[]; .layer == "top" and .keyboard_interactivity == "on_demand" and (.focused | not))' \
        "$EVENTS" > /dev/null; then
      return 0
    fi
    sleep 0.025
  done
  echo "missing keyboard-only event: $(< "$EVENTS")"
  return 1
}
await_keyboard_event
panel_command margins moved 10 0 0 0
expect_count unchanged 1
await_outputs_y 50
"$UMBRIEL" outputs --json | jq -e '.[0].usable_area.y == 50' > /dev/null

# Keep two sizes in flight. Only the newest matters, even when returning to the previously acknowledged width.
panel_command margins narrower 10 20 0 0
await_lines "$PANEL" 'configured-size=1260x40$' 1 0.025
panel_command margins restored 10 0 0 0
await_lines "$PANEL" 'configured-size=1280x40$' 2 0.025
panel_command margins repositioned 15 0 0 0
expect_count latest 3
await_outputs_y 55
# Only usable-area changes emit outputs events: initial (0), panel map (40), vertical moves (50, 55).
if ! jq -es '[.[].data[0].usable_area.y] == [0, 40, 50, 55]' "$OUTPUT_EVENTS" > /dev/null; then
  echo "unexpected outputs events: $(jq -cs '[.[].data[0].usable_area.y]' "$OUTPUT_EVENTS")"
  exit 1
fi
panel_command ack resized
panel_command draw applied
printf 'unmap hidden\nmap again\n' >&"$panel"
await_lines "$PANEL" 'configured-size=1280x40$' 3 0.025
panel_command ack remap
panel_command draw remapped
expect_count fresh 4
printf 'sync finished\n' >&"$other"
await_lines "$OTHER" 'done finished' 1 0.025
[[ $(events "$OTHER" configured-size=) == 1 ]] || { echo "sibling was reconfigured: $(< "$OTHER")"; exit 1; }
echo 'layer configures follow size changes and remaps, not moves, keyboard state, or repeated arrangement'
