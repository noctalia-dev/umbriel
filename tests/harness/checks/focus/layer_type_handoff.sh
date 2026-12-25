#!/usr/bin/env bash
# harness: outputs=2
# Window and overview lifecycle for focus-on-type: shortcut badges consume their digit, printable keys stay ignored
# while the window switcher is open, Escape and Return close to the window, a fullscreen window no longer hides a top
# layer in the interactive overview, deferred and focused layers keep handoff behavior, typing in the closing
# overview does not focus a layer while a direct on_demand map takes focus, and a covered top exclusive layer does not
# take focus through a focus action during the closing animation.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly LAYER_CLIENT="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly WINDOW_CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly KEY_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-keys.log"
readonly TOP_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-top.log"
readonly OVERLAY_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-overlay.log"
readonly OTHER_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-other.log"
readonly OVERLAY3_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-overlay3.log"
readonly DIRECT_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-direct.log"
readonly TOP_EXCLUSIVE_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-top-exclusive.log"
readonly WINDOW_LOG="$UMBRIEL_RUNTIME_DIR/layer-handoff-window.log"
readonly OVERVIEW_EVENTS="$UMBRIEL_RUNTIME_DIR/layer-handoff-overview.log"

if [[ ! -x $POINTER || ! -x $LAYER_CLIENT || ! -x $WINDOW_CLIENT ]]; then
  echo "layer focus-on-type handoff helpers are not available"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[output.HEADLESS-1]
position = [0, 0]

[output.HEADLESS-2]
position = [1280, 0]

[[layer_rule]]
match.namespace = "^umbriel-output-restore-regression$"
focus_on_type_in_overview = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL" subscribe overview > "$OVERVIEW_EVENTS" 2>&1 &
for _ in $(seq 40); do
  [[ -s $OVERVIEW_EVENTS ]] && break
  sleep 0.05
done

mapped_layers() {
  "$UMBRIEL" layers --json | jq '[.[] | select(.mapped)] | length'
}

wait_layers() {
  local want=$1
  for _ in $(seq 60); do
    [[ $(mapped_layers) == "$want" ]] && return 0
    sleep 0.05
  done
  echo "expected $want mapped layers, got: $("$UMBRIEL" layers --json)"
  return 1
}

wait_overview() {
  local want=$1 state=
  for _ in $(seq 60); do
    state=$(jq -r 'select(.event == "overview") | .data.open' "$OVERVIEW_EVENTS" 2>/dev/null | tail -n 1)
    [[ $state == "$want" ]] && return 0
    sleep 0.05
  done
  echo "expected overview open=$want, got '${state:-none}': $(tr '\n' '|' < "$OVERVIEW_EVENTS")"
  return 1
}

mkfifo "$UMBRIEL_RUNTIME_DIR/handoff-keys.fifo" "$UMBRIEL_RUNTIME_DIR/handoff-top.fifo" \
  "$UMBRIEL_RUNTIME_DIR/handoff-overlay.fifo" "$UMBRIEL_RUNTIME_DIR/handoff-other.fifo" \
  "$UMBRIEL_RUNTIME_DIR/handoff-overlay3.fifo" "$UMBRIEL_RUNTIME_DIR/handoff-direct.fifo" \
  "$UMBRIEL_RUNTIME_DIR/handoff-top-exclusive.fifo"
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" keyboard-only \
  mark started hold \
  tap 2 mark shortcut hold \
  tap 33 mark switcher-typed hold \
  tap 20 mark window-release hold \
  tap 1 mark escape hold \
  tap 28 mark return hold \
  tap 31 mark fullscreen-top hold \
  tap 22 mark deferred-focus hold \
  tap 32 mark closing-typed hold \
  < "$UMBRIEL_RUNTIME_DIR/handoff-keys.fifo" > "$KEY_LOG" 2>&1 &
exec {key_fd}> "$UMBRIEL_RUNTIME_DIR/handoff-keys.fifo"
await_events "$KEY_LOG" started 1 "the virtual keyboard"

"$POINTER" 1280 720 output HEADLESS-1 move 100 100 > /dev/null 2>&1
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 40 keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/handoff-top.fifo" > "$TOP_LOG" 2>&1 &
exec {top_fd}> "$UMBRIEL_RUNTIME_DIR/handoff-top.fifo"
await_events "$TOP_LOG" ready 1 "the top layer"

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 0 overlay-layer keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/handoff-overlay.fifo" > "$OVERLAY_LOG" 2>&1 &
exec {overlay_fd}> "$UMBRIEL_RUNTIME_DIR/handoff-overlay.fifo"
await_events "$OVERLAY_LOG" ready 1 "the overlay layer"

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-2 0 overlay-layer keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/handoff-other.fifo" > "$OTHER_LOG" 2>&1 &
exec {other_fd}> "$UMBRIEL_RUNTIME_DIR/handoff-other.fifo"
await_events "$OTHER_LOG" ready 1 "the other-output overlay layer"

layer_keyboard() {
  local fd=$1 log=$2 label=$3 mode=$4
  printf 'keyboard %s %s\n' "$label" "$mode" >&"$fd"
  await_lines "$log" "done $label callbacks 1" 1
}

sync_layer() {
  local fd=$1 log=$2 label=$3
  printf 'frames %s 1\n' "$label" >&"$fd"
  await_lines "$log" "done $label callbacks 1" 1
}

sync_layers() {
  local label=$1
  sync_layer "$top_fd" "$TOP_LOG" "$label-top"
  sync_layer "$overlay_fd" "$OVERLAY_LOG" "$label-overlay"
}

advance_keyboard() {
  local label=$1
  printf '\n' >&"$key_fd"
  await_events "$KEY_LOG" "$label" 1 "the virtual keyboard phase '$label'"
}

layer_keyboard "$top_fd" "$TOP_LOG" top-arm on-demand
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-arm on-demand
layer_keyboard "$other_fd" "$OTHER_LOG" other-arm on-demand
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$OVERLAY_LOG" keyboard-enter) != 0 \
  || $(events "$OTHER_LOG" keyboard-enter) != 0 ]]; then
  echo "committing on_demand took keyboard focus before any key was typed"
  exit 1
fi

"$WINDOW_CLIENT" layer-type-window > "$WINDOW_LOG" 2>&1 &
window_id=
for _ in $(seq 60); do
  window_id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "layer-type-window") | .id' | head -n 1)
  [[ -n $window_id && $window_id != null ]] && break
  sleep 0.05
done
if [[ -z $window_id || $window_id == null ]]; then
  echo "the test window never mapped: $("$UMBRIEL" windows --json)"
  exit 1
fi

# An overview shortcut-badge key is consumed by the overview and closes it on the window card instead of focusing
# the armed layer.
"$UMBRIEL" settle > /dev/null
overlay_enters=$(events "$OVERLAY_LOG" keyboard-enter)
top_enters=$(events "$TOP_LOG" keyboard-enter)
window_enters=$(events "$WINDOW_LOG" keyboard-enter)
advance_keyboard shortcut
wait_overview false
await_events "$WINDOW_LOG" keyboard-enter "$((window_enters + 1))" "the window after its shortcut badge was pressed"
sync_layers shortcut
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != "$overlay_enters" \
  || $(events "$OVERLAY_LOG" 'keyboard-key code=2 state=') != 0 \
  || $(events "$TOP_LOG" keyboard-enter) != "$top_enters" \
  || $(events "$TOP_LOG" 'keyboard-key code=2 state=') != 0 ]]; then
  echo "an overview shortcut key focused a layer surface"
  exit 1
fi

# A printable key while the window switcher is open is ignored instead of focusing an armed layer.
window_leaves=$(events "$WINDOW_LOG" keyboard-leave)
"$UMBRIEL" msg window-switcher-open > /dev/null
"$UMBRIEL" settle > /dev/null
await_events "$WINDOW_LOG" keyboard-leave "$((window_leaves + 1))" "the window while the switcher is open"
overlay_enters=$(events "$OVERLAY_LOG" keyboard-enter)
top_enters=$(events "$TOP_LOG" keyboard-enter)
advance_keyboard switcher-typed
sync_layers switcher-typed
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != "$overlay_enters" \
  || $(events "$OVERLAY_LOG" 'keyboard-key code=33') != 0 \
  || $(events "$TOP_LOG" keyboard-enter) != "$top_enters" \
  || $(events "$TOP_LOG" 'keyboard-key code=33') != 0 \
  || $(events "$WINDOW_LOG" 'key 33 ') != 0 ]]; then
  echo "typing in the window switcher focused a layer or reached the window"
  exit 1
fi
window_enters=$(events "$WINDOW_LOG" keyboard-enter)
"$UMBRIEL" msg window-switcher-close > /dev/null
"$UMBRIEL" settle > /dev/null
await_events "$WINDOW_LOG" keyboard-enter "$((window_enters + 1))" "the window after the switcher closed"

# Reopen the overview: typing focuses the matching overlay surface and forwards the press and release.
window_leaves=$(events "$WINDOW_LOG" keyboard-leave)
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true
await_events "$WINDOW_LOG" keyboard-leave "$((window_leaves + 1))" "the window when the overview reopens"
advance_keyboard window-release
await_events "$OVERLAY_LOG" 'keyboard-enter keys=0' 1 "the overlay layer after window release"
await_events "$OVERLAY_LOG" 'keyboard-key code=20 state=1' 1 "the overlay layer after window release"
await_events "$OVERLAY_LOG" 'keyboard-key code=20 state=0' 1 "the overlay layer after window release"
sync_layer "$top_fd" "$TOP_LOG" window-release-top
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" 'keyboard-key code=20') != 0 ]]; then
  echo "the top layer received window-release typing: $(tr '\n' '|' < "$TOP_LOG")"
  exit 1
fi

# Escape and Return keep their overview-close behavior instead of focusing the armed layer, and closing returns the
# keyboard to the focused window behind it.
overlay_leaves=$(events "$OVERLAY_LOG" keyboard-leave)
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-drop none
await_events "$OVERLAY_LOG" keyboard-leave "$((overlay_leaves + 1))" "the overlay layer before Escape"
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-rearm on-demand
window_enters=$(events "$WINDOW_LOG" keyboard-enter)
advance_keyboard escape
wait_overview false
sync_layers escape
await_events "$WINDOW_LOG" keyboard-enter "$((window_enters + 1))" "the window after Escape closed the overview"
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 1 || $(events "$OVERLAY_LOG" 'keyboard-key code=1 state=') != 0 \
  || $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" 'keyboard-key code=1 state=') != 0 ]]; then
  echo "Escape focused a layer surface instead of closing the overview"
  exit 1
fi

window_leaves=$(events "$WINDOW_LOG" keyboard-leave)
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true
await_events "$WINDOW_LOG" keyboard-leave "$((window_leaves + 1))" "the window when the overview reopens before Return"
window_enters=$(events "$WINDOW_LOG" keyboard-enter)
advance_keyboard return
wait_overview false
sync_layers return
await_events "$WINDOW_LOG" keyboard-enter "$((window_enters + 1))" "the window after Return closed the overview"
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 1 || $(events "$OVERLAY_LOG" 'keyboard-key code=28 state=') != 0 \
  || $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" 'keyboard-key code=28 state=') != 0 ]]; then
  echo "Return focused a layer surface instead of closing the overview"
  exit 1
fi

# A fullscreen window no longer hides top layers in the interactive overview, so typing there can focus a matching
# top surface. Closing the overview restores the covered window's focus.
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-fullscreen-drop none
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
if ! "$UMBRIEL" windows --json | jq -e --arg id "$window_id" 'any(.[]; .id == $id and .fullscreen)' > /dev/null; then
  echo "the window did not enter fullscreen: $("$UMBRIEL" windows --json)"
  exit 1
fi
window_leaves=$(events "$WINDOW_LOG" keyboard-leave)
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true
await_events "$WINDOW_LOG" keyboard-leave "$((window_leaves + 1))" "the fullscreen window when the overview opens"
advance_keyboard fullscreen-top
await_events "$TOP_LOG" 'keyboard-enter keys=0' 1 "the top layer over fullscreen"
await_events "$TOP_LOG" 'keyboard-key code=31 state=1' 1 "the top layer over fullscreen"
await_events "$TOP_LOG" 'keyboard-key code=31 state=0' 1 "the top layer over fullscreen"
sync_layer "$overlay_fd" "$OVERLAY_LOG" fullscreen-top-overlay
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 1 || $(events "$OVERLAY_LOG" 'keyboard-key code=31') != 0 ]]; then
  echo "a lower overlay layer took fullscreen top-layer typing"
  exit 1
fi
window_enters=$(events "$WINDOW_LOG" keyboard-enter)
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview false
await_events "$TOP_LOG" keyboard-leave 1 "the top layer leaving the covered fullscreen output"
await_events "$WINDOW_LOG" keyboard-enter "$((window_enters + 1))" "the fullscreen window after the overview closes"
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
if ! "$UMBRIEL" windows --json | jq -e --arg id "$window_id" 'any(.[]; .id == $id and (.fullscreen | not))' > /dev/null; then
  echo "the window did not leave fullscreen: $("$UMBRIEL" windows --json)"
  exit 1
fi

# A layer that took focus from a focused window leaves that window deferred. Opening the overview and typing into the
# layer must still release the layer's stale seat focus when it drops to none, and closing the overview must return
# the keyboard to that window.
"$UMBRIEL" msg window-focus "$window_id" > /dev/null
"$UMBRIEL" settle > /dev/null
LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 0 overlay-layer keyboard=on-demand \
  < "$UMBRIEL_RUNTIME_DIR/handoff-overlay3.fifo" > "$OVERLAY3_LOG" 2>&1 &
exec {overlay3_fd}> "$UMBRIEL_RUNTIME_DIR/handoff-overlay3.fifo"
await_events "$OVERLAY3_LOG" ready 1 "the deferred-focus overlay layer"
await_events "$OVERLAY3_LOG" 'keyboard-enter keys=0' 1 "the deferred-focus overlay layer mapping"
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true
await_events "$OVERLAY3_LOG" keyboard-leave 1 "the deferred-focus overlay layer when the overview opens"
advance_keyboard deferred-focus
await_events "$OVERLAY3_LOG" 'keyboard-enter keys=0' 2 "the deferred-focus overlay layer"
await_events "$OVERLAY3_LOG" 'keyboard-key code=22 state=1' 1 "the deferred-focus overlay layer"
await_events "$OVERLAY3_LOG" 'keyboard-key code=22 state=0' 1 "the deferred-focus overlay layer"
layer_keyboard "$overlay3_fd" "$OVERLAY3_LOG" overlay3-drop none
await_events "$OVERLAY3_LOG" keyboard-leave 2 "the deferred-focus overlay layer after dropping to none"
layer_keyboard "$overlay3_fd" "$OVERLAY3_LOG" overlay3-rearm on-demand
if [[ $(events "$OVERLAY3_LOG" keyboard-enter) != 2 ]]; then
  echo "re-arming on_demand kept focus on the layer with a deferred window"
  exit 1
fi
window_enters=$(events "$WINDOW_LOG" keyboard-enter)
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview false
await_events "$WINDOW_LOG" keyboard-enter "$((window_enters + 1))" "the deferred window after the overview closes"

# Typing in the closing overview no longer triggers focus-on-type, while a direct on_demand map takes focus at once.
"$POINTER" 1280 720 output HEADLESS-2 move 100 100 > /dev/null 2>&1
"$UMBRIEL" settle > /dev/null
sed -i '/^\[animation\]$/,/^\[/{s/^enabled = false/enabled = true/}' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation.overview]
duration_ms = 1000
curve = "linear"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" clock-advance 2000
wait_overview true
other_enters=$(events "$OTHER_LOG" keyboard-enter)
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" clock-advance 100
wait_overview false
advance_keyboard closing-typed
sync_layer "$other_fd" "$OTHER_LOG" closing-typed-other
if [[ $(events "$OTHER_LOG" keyboard-enter) != "$other_enters" \
  || $(events "$OTHER_LOG" 'keyboard-key code=32') != 0 ]]; then
  echo "typing in the closing overview focused a focus-on-type layer"
  exit 1
fi
LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-2 0 overlay-layer keyboard=on-demand \
  < "$UMBRIEL_RUNTIME_DIR/handoff-direct.fifo" > "$DIRECT_LOG" 2>&1 &
exec {direct_fd}> "$UMBRIEL_RUNTIME_DIR/handoff-direct.fifo"
await_events "$DIRECT_LOG" ready 1 "the direct on_demand layer during the closing overview"
await_events "$DIRECT_LOG" 'keyboard-enter keys=0' 1 "the direct on_demand layer during the closing overview"
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" clock-resume
"$UMBRIEL" settle > /dev/null
wait_overview false

# A top exclusive layer covered by fullscreen keeps the desktop's focus policy during the closing animation, so a
# focus action during the close must not focus it or steal the handoff from the covered window.
"$POINTER" 1280 720 output HEADLESS-1 move 100 100 > /dev/null 2>&1
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg window-focus "$window_id" > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
if ! "$UMBRIEL" windows --json | jq -e --arg id "$window_id" 'any(.[]; .id == $id and .fullscreen)' > /dev/null; then
  echo "the window did not enter fullscreen for the closing handoff: $("$UMBRIEL" windows --json)"
  exit 1
fi
mapped_before=$(mapped_layers)
LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 40 keyboard=exclusive \
  < "$UMBRIEL_RUNTIME_DIR/handoff-top-exclusive.fifo" > "$TOP_EXCLUSIVE_LOG" 2>&1 &
exec {top_exclusive_fd}> "$UMBRIEL_RUNTIME_DIR/handoff-top-exclusive.fifo"
wait_layers "$((mapped_before + 1))"
if [[ $(events "$TOP_EXCLUSIVE_LOG" keyboard-enter) != 0 ]]; then
  echo "a covered top exclusive layer took focus while fullscreen covered it"
  exit 1
fi
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" clock-advance 2000
wait_overview true
sync_layer "$top_exclusive_fd" "$TOP_EXCLUSIVE_LOG" top-exclusive-open
if [[ $(events "$TOP_EXCLUSIVE_LOG" keyboard-enter) != 0 ]]; then
  echo "the interactive overview focused a covered top exclusive layer on open"
  exit 1
fi
"$UMBRIEL" msg overview-close > /dev/null
wait_overview false
"$UMBRIEL" clock-advance 100
"$UMBRIEL" msg window-focus "$window_id" > /dev/null
sync_layer "$top_exclusive_fd" "$TOP_EXCLUSIVE_LOG" top-exclusive-closing-focus
if [[ $(events "$TOP_EXCLUSIVE_LOG" keyboard-enter) != 0 ]]; then
  echo "a covered top exclusive layer took focus through the closing overview"
  exit 1
fi
window_enters=$(events "$WINDOW_LOG" keyboard-enter)
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" clock-resume
"$UMBRIEL" settle > /dev/null
wait_overview false
await_events "$WINDOW_LOG" keyboard-enter "$((window_enters + 1))" "the fullscreen window after the closing animation"

echo "focus-on-type keeps window, switcher, fullscreen, deferred, and closing overview handoff behavior"
