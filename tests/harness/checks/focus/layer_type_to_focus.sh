#!/usr/bin/env bash
# harness: outputs=2
# In the interactive overview, typing a printable key focuses the topmost matching on-demand overlay/top layer
# surface and forwards the key with its modifiers. Non-typing keys, Compose/dead keys, bound keybinds, and global
# shortcuts keep existing overview behavior; non-matching, namespace-mismatched, none, and exclusive layers are
# ignored; focused surfaces keep the keyboard even when a higher matching surface is armed; config reloads update the
# rule; overlay wins over top, uppermost same-layer surfaces win, direct on_demand mapping waits for typing, and a key
# from another keyboard enters with that keyboard's modifiers. Layout-switched non-ASCII typing, other-output
# targeting, and focused-layer handoff preserve their behavior.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly LAYER_CLIENT="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly GLOBAL_CLIENT="${UMBRIEL_GLOBAL_SHORTCUTS_CLIENT:-./build-debug/tests/global-shortcuts-client}"
readonly KEY_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-keys.log"
readonly KEY_B_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-keys-b.log"
readonly TOP_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-top.log"
readonly TOP2_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-top2.log"
readonly OVERLAY_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-overlay.log"
readonly OTHER_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-other.log"
readonly NONE_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-none.log"
readonly NONMATCH_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-nonmatch.log"
readonly EXCLUSIVE_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-exclusive.log"
readonly SHORTCUT_LOG="$UMBRIEL_RUNTIME_DIR/layer-type-shortcuts.log"
readonly OVERVIEW_EVENTS="$UMBRIEL_RUNTIME_DIR/layer-type-overview.log"
readonly SHORTCUT_TOKEN="$UMBRIEL_RUNTIME_DIR/layer-type-shortcut-token"

if [[ ! -x $POINTER || ! -x $LAYER_CLIENT || ! -x $GLOBAL_CLIENT ]]; then
  echo "layer focus-on-type helpers are not available"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[output.HEADLESS-1]
position = [0, 0]

[output.HEADLESS-2]
position = [1280, 0]

[keybinds]
"p" = "overview-open"

[global_shortcuts."org.test.App"]
talk = "Ctrl+M"

[[layer_rule]]
match.namespace = "^umbriel-output-restore-regression$"
match.layer = "overlay"
focus_on_type_in_overview = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL" subscribe overview > "$OVERVIEW_EVENTS" 2>&1 &
for _ in $(seq 40); do
  [[ -s $OVERVIEW_EVENTS ]] && break
  sleep 0.05
done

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

mkfifo "$UMBRIEL_RUNTIME_DIR/keys.fifo" "$UMBRIEL_RUNTIME_DIR/keys-b.fifo" "$UMBRIEL_RUNTIME_DIR/top.fifo" \
  "$UMBRIEL_RUNTIME_DIR/top2.fifo" "$UMBRIEL_RUNTIME_DIR/overlay.fifo" "$UMBRIEL_RUNTIME_DIR/other.fifo" \
  "$UMBRIEL_RUNTIME_DIR/none.fifo" "$UMBRIEL_RUNTIME_DIR/nonmatch.fifo" "$UMBRIEL_RUNTIME_DIR/exclusive.fifo" \
  "$UMBRIEL_RUNTIME_DIR/shortcuts.fifo"
env XKB_DEFAULT_LAYOUT="us,ru" XKB_DEFAULT_VARIANT="intl," XKB_DEFAULT_OPTIONS="compose:ralt" \
  "$POINTER" "$OUTPUT_W" "$OUTPUT_H" keyboard-only \
  mark started hold \
  key-press 42 key-release 42 key-press 29 key-release 29 key-press 56 key-release 56 key-press 125 key-release 125 \
  tap 105 tap 103 tap 108 tap 106 tap 14 tap 15 tap 111 tap 40 tap 100 tap 59 mark non-typing hold \
  tap 25 mark keybind hold \
  mod control tap 50 mod none mark global-shortcut hold \
  tap 16 tap 24 mark typed hold \
  tap 30 mark focused-higher hold \
  mod shift mark nonseat-hold hold mod none mark nonseat-release hold \
  key-press 42 mod shift tap 16 mod none key-release 42 mark shifted hold \
  tap 17 mark disabled hold \
  tap 18 mark enabled hold \
  group 1 tap 16 mark non-ascii hold \
  group 0 tap 17 mark top-focused hold \
  tap 18 mark top-next hold \
  tap 19 mark overlay-priority hold \
  tap 23 mark other-output hold \
  tap 26 mark exclusive-blocked hold \
  < "$UMBRIEL_RUNTIME_DIR/keys.fifo" > "$KEY_LOG" 2>&1 &
exec {key_fd}> "$UMBRIEL_RUNTIME_DIR/keys.fifo"
await_events "$KEY_LOG" started 1 "the virtual keyboard"

"$POINTER" "$OUTPUT_W" "$OUTPUT_H" keyboard-only \
  mark started hold tap 21 mark keyed hold \
  < "$UMBRIEL_RUNTIME_DIR/keys-b.fifo" > "$KEY_B_LOG" 2>&1 &
exec {key_b_fd}> "$UMBRIEL_RUNTIME_DIR/keys-b.fifo"
await_events "$KEY_B_LOG" started 1 "the second virtual keyboard"

"$GLOBAL_CLIENT" seed "$SHORTCUT_TOKEN" org.test.App talk CTRL+m
"$GLOBAL_CLIENT" < "$UMBRIEL_RUNTIME_DIR/shortcuts.fifo" > "$SHORTCUT_LOG" 2>&1 &
exec {shortcut_fd}> "$UMBRIEL_RUNTIME_DIR/shortcuts.fifo"
await_events "$SHORTCUT_LOG" ready 1 "the global shortcut client"
printf 'new org.test.App\nrestore %s\nadd talk CTRL+m\nbind\n' "$SHORTCUT_TOKEN" >&"$shortcut_fd"
await_events "$SHORTCUT_LOG" 'bound session=0 .*status=0' 1 "the restored global shortcut"

"$POINTER" 1280 720 output HEADLESS-1 move 100 100 > /dev/null 2>&1
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 40 keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/top.fifo" > "$TOP_LOG" 2>&1 &
exec {top_fd}> "$UMBRIEL_RUNTIME_DIR/top.fifo"
await_events "$TOP_LOG" ready 1 "the top layer"

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 0 overlay-layer keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/overlay.fifo" > "$OVERLAY_LOG" 2>&1 &
exec {overlay_fd}> "$UMBRIEL_RUNTIME_DIR/overlay.fifo"
await_events "$OVERLAY_LOG" ready 1 "the overlay layer"

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-2 0 overlay-layer keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/other.fifo" > "$OTHER_LOG" 2>&1 &
exec {other_fd}> "$UMBRIEL_RUNTIME_DIR/other.fifo"
await_events "$OTHER_LOG" ready 1 "the other-output overlay layer"

# A matching surface with keyboard interactivity none stays above the armed overlay and must never be selected.
LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 0 overlay-layer keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/none.fifo" > "$NONE_LOG" 2>&1 &
exec {none_fd}> "$UMBRIEL_RUNTIME_DIR/none.fifo"
await_events "$NONE_LOG" ready 1 "the none-interactivity overlay layer"

# A matching on-demand surface above the armed overlay, but with a namespace no rule matches, must never be selected.
LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 0 overlay-layer keyboard=none namespace=nonmatching-launcher \
  < "$UMBRIEL_RUNTIME_DIR/nonmatch.fifo" > "$NONMATCH_LOG" 2>&1 &
exec {nonmatch_fd}> "$UMBRIEL_RUNTIME_DIR/nonmatch.fifo"
await_events "$NONMATCH_LOG" ready 1 "the non-matching-namespace overlay layer"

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
  sync_layer "$none_fd" "$NONE_LOG" "$label-none"
}

layer_keyboard "$top_fd" "$TOP_LOG" top-arm on-demand
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-arm on-demand
layer_keyboard "$other_fd" "$OTHER_LOG" other-arm on-demand
layer_keyboard "$nonmatch_fd" "$NONMATCH_LOG" nonmatch-arm on-demand
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$OVERLAY_LOG" keyboard-enter) != 0 \
  || $(events "$OTHER_LOG" keyboard-enter) != 0 || $(events "$NONE_LOG" keyboard-enter) != 0 \
  || $(events "$NONMATCH_LOG" keyboard-enter) != 0 ]]; then
  echo "committing on_demand took keyboard focus before any key was typed"
  exit 1
fi

advance_keyboard() {
  local label=$1
  printf '\n' >&"$key_fd"
  await_events "$KEY_LOG" "$label" 1 "the virtual keyboard phase '$label'"
}

# Modifier-only presses, all arrows, Backspace, Tab, Delete, F1, Compose, and dead keys leave every surface unfocused.
advance_keyboard non-typing
sync_layers non-typing
sync_layer "$nonmatch_fd" "$NONMATCH_LOG" non-typing-nonmatch
sync_layer "$other_fd" "$OTHER_LOG" non-typing-other
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$OVERLAY_LOG" keyboard-enter) != 0 \
  || $(events "$NONE_LOG" keyboard-enter) != 0 || $(events "$NONMATCH_LOG" keyboard-enter) != 0 \
  || $(events "$OTHER_LOG" keyboard-enter) != 0 ]]; then
  echo "a non-typing key focused a layer surface"
  exit 1
fi
if [[ $(events "$TOP_LOG" keyboard-key) != 0 || $(events "$OVERLAY_LOG" keyboard-key) != 0 \
  || $(events "$NONE_LOG" keyboard-key) != 0 || $(events "$NONMATCH_LOG" keyboard-key) != 0 \
  || $(events "$OTHER_LOG" keyboard-key) != 0 ]]; then
  echo "a non-typing key reached a layer surface"
  exit 1
fi

# A bound keybind and a global shortcut both win before focus-on-type.
advance_keyboard keybind
sync_layers keybind
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 0 || $(events "$OVERLAY_LOG" keyboard-key) != 0 ]]; then
  echo "a bound keybind focused the layer surface"
  exit 1
fi
advance_keyboard global-shortcut
await_events "$SHORTCUT_LOG" 'activated session=0 id=talk' 1 "the global shortcut"
sync_layers global-shortcut
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 0 || $(events "$OVERLAY_LOG" keyboard-key) != 0 ]]; then
  echo "a global shortcut focused the layer surface"
  exit 1
fi

# The first printable key focuses the matching overlay surface, skipping the non-matching top, the namespace-mismatched
# overlay above it, and the matching none surface. The press and release are forwarded with an empty enter key list,
# and a second key while focused reaches the same surface without a new enter.
advance_keyboard typed
await_events "$OVERLAY_LOG" 'keyboard-enter keys=0' 1 "the overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=16 state=1' 1 "the overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=16 state=0' 1 "the overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=24 state=1' 1 "the already-focused overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=24 state=0' 1 "the already-focused overlay layer"
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 1 ]]; then
  echo "typing again into the focused layer sent another keyboard enter"
  exit 1
fi
sync_layers typed
sync_layer "$nonmatch_fd" "$NONMATCH_LOG" typed-nonmatch
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" keyboard-key) != 0 \
  || $(events "$NONE_LOG" keyboard-enter) != 0 || $(events "$NONE_LOG" keyboard-key) != 0 \
  || $(events "$NONMATCH_LOG" keyboard-enter) != 0 || $(events "$NONMATCH_LOG" keyboard-key) != 0 ]]; then
  echo "the non-matching, namespace-mismatched, or none-interactivity layer received keyboard input"
  exit 1
fi

# Arming a higher matching surface while the layer already holds the keyboard leaves focus on that layer.
layer_keyboard "$none_fd" "$NONE_LOG" none-focus-arm on-demand
advance_keyboard focused-higher
await_events "$OVERLAY_LOG" 'keyboard-key code=30 state=1' 1 "the already-focused overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=30 state=0' 1 "the already-focused overlay layer"
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 1 || $(events "$NONE_LOG" keyboard-enter) != 0 \
  || $(events "$NONE_LOG" 'keyboard-key code=30') != 0 ]]; then
  echo "arming a higher matching surface moved the keyboard off the focused layer"
  exit 1
fi
layer_keyboard "$none_fd" "$NONE_LOG" none-focus-drop none

# Dropping to none and back to on_demand releases focus to the overview without refocusing the layer.
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-drop-1 none
await_events "$OVERLAY_LOG" keyboard-leave 1 "the overlay layer"
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-rearm-1 on-demand
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 1 ]]; then
  echo "re-arming on_demand immediately took focus back from the overview"
  exit 1
fi

# A press from a second keyboard uses that keyboard's modifiers for the enter, not the active seat keyboard's.
advance_keyboard nonseat-hold
printf '\n' >&"$key_b_fd"
await_events "$KEY_B_LOG" keyed 1 "the second virtual keyboard"
await_events "$OVERLAY_LOG" 'keyboard-enter keys=0' 2 "the overlay layer from the second keyboard"
await_events "$OVERLAY_LOG" 'keyboard-key code=21 state=1' 1 "the overlay layer from the second keyboard"
await_events "$OVERLAY_LOG" 'keyboard-key code=21 state=0' 1 "the overlay layer from the second keyboard"
enter_line=$(grep -n '^keyboard-enter ' "$OVERLAY_LOG" | tail -n 1 | cut -d: -f1)
block=$(tail -n +"$enter_line" "$OVERLAY_LOG")
if ! grep -q '^keyboard-modifiers depressed=0 latched=0 locked=0 group=0$' <<<"$block"; then
  echo "the second keyboard's enter carried the active seat keyboard's modifiers: $block"
  exit 1
fi
if ! grep -q '^keyboard-key code=21 state=1$' <<<"$block" || ! grep -q '^keyboard-key code=21 state=0$' <<<"$block"; then
  echo "the second keyboard's trigger key was not forwarded: $block"
  exit 1
fi
sync_layer "$top_fd" "$TOP_LOG" nonseat-top
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" keyboard-key) != 0 ]]; then
  echo "the non-matching top layer received second-keyboard input"
  exit 1
fi

layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-drop-2 none
await_events "$OVERLAY_LOG" keyboard-leave 2 "the overlay layer"
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-rearm-2 on-demand
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 2 ]]; then
  echo "re-arming on_demand after the second keyboard immediately took focus"
  exit 1
fi
advance_keyboard nonseat-release

# Shift held before the letter is listed in the enter keys and modifiers, and the letter follows as a key event.
advance_keyboard shifted
await_events "$OVERLAY_LOG" 'keyboard-enter keys=1 code=42' 1 "the overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=16 state=1' 2 "the overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=16 state=0' 2 "the overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=42 state=0' 1 "the overlay layer"
enter_line=$(grep -n '^keyboard-enter ' "$OVERLAY_LOG" | tail -n 1 | cut -d: -f1)
block=$(tail -n +"$enter_line" "$OVERLAY_LOG")
if ! grep -q '^keyboard-modifiers depressed=1 latched=0 locked=0 group=0$' <<<"$block"; then
  echo "shifted enter did not carry the held Shift modifier: $block"
  exit 1
fi
if ! grep -q '^keyboard-key code=16 state=1$' <<<"$block" || ! grep -q '^keyboard-key code=16 state=0$' <<<"$block" \
  || ! grep -q '^keyboard-key code=42 state=0$' <<<"$block"; then
  echo "shifted typing did not forward the letter press/release and Shift release: $block"
  exit 1
fi
sync_layer "$top_fd" "$TOP_LOG" shifted-top
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" keyboard-key) != 0 ]]; then
  echo "the non-matching top layer received shifted keyboard input"
  exit 1
fi

layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-drop-3 none
await_events "$OVERLAY_LOG" keyboard-leave 3 "the overlay layer"
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-rearm-3 on-demand

# Disabling the rule on reload stops focus-on-type; enabling it again arms the same mapped surface.
sed -i 's/focus_on_type_in_overview = true/focus_on_type_in_overview = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
advance_keyboard disabled
sync_layers disabled
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 3 || $(events "$OVERLAY_LOG" 'keyboard-key code=17') != 0 ]]; then
  echo "a disabled rule still focused the layer surface: $(tr '\n' '|' < "$OVERLAY_LOG")"
  exit 1
fi

sed -i 's/focus_on_type_in_overview = false/focus_on_type_in_overview = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
advance_keyboard enabled
await_events "$OVERLAY_LOG" 'keyboard-enter keys=0' 3 "the re-enabled overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=18 state=1' 1 "the re-enabled overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=18 state=0' 1 "the re-enabled overlay layer"
sync_layer "$top_fd" "$TOP_LOG" enabled-top
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" keyboard-key) != 0 ]]; then
  echo "the non-matching top layer received keyboard input after reload"
  exit 1
fi

# A layout-switched non-ASCII character also triggers focus-on-type and carries the new group in its modifiers.
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-drop-4 none
await_events "$OVERLAY_LOG" keyboard-leave 4 "the overlay layer"
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-rearm-4 on-demand
advance_keyboard non-ascii
await_events "$OVERLAY_LOG" 'keyboard-enter keys=0' 4 "the non-ASCII overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=16 state=1' 3 "the non-ASCII overlay layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=16 state=0' 3 "the non-ASCII overlay layer"
enter_line=$(grep -n '^keyboard-enter ' "$OVERLAY_LOG" | tail -n 1 | cut -d: -f1)
block=$(tail -n +"$enter_line" "$OVERLAY_LOG")
if ! grep -q '^keyboard-modifiers depressed=0 latched=0 locked=0 group=1$' <<<"$block"; then
  echo "non-ASCII enter did not carry the switched layout group: $block"
  exit 1
fi
if ! grep -q '^keyboard-key code=16 state=1$' <<<"$block" || ! grep -q '^keyboard-key code=16 state=0$' <<<"$block"; then
  echo "non-ASCII typing did not forward the press and release: $block"
  exit 1
fi
sync_layer "$other_fd" "$OTHER_LOG" non-ascii-other
if [[ $(events "$OTHER_LOG" keyboard-enter) != 0 || $(events "$OTHER_LOG" keyboard-key) != 0 ]]; then
  echo "a surface on a non-preferred output received typing: $(tr '\n' '|' < "$OTHER_LOG")"
  exit 1
fi

# Switch the rule to top layers. A mapped top surface with direct on_demand waits for typing; two matching top
# surfaces then prefer the uppermost, and unmapping it leaves the next top surface to take focus on the next key.
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-drop-5 none
await_events "$OVERLAY_LOG" keyboard-leave 5 "the overlay layer"
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-rearm-5 on-demand
sed -i 's/match.layer = "overlay"/match.layer = "top"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 40 keyboard=on-demand \
  < "$UMBRIEL_RUNTIME_DIR/top2.fifo" > "$TOP2_LOG" 2>&1 &
exec {top2_fd}> "$UMBRIEL_RUNTIME_DIR/top2.fifo"
await_events "$TOP2_LOG" ready 1 "the direct on-demand top layer"
if [[ $(events "$TOP2_LOG" keyboard-enter) != 0 ]]; then
  echo "a direct on_demand mapping took keyboard focus while the overview was interactive"
  exit 1
fi
sync_layer "$top2_fd" "$TOP2_LOG" top2-map-sync
if [[ $(events "$TOP2_LOG" keyboard-enter) != 0 || $(events "$TOP2_LOG" keyboard-key) != 0 ]]; then
  echo "a direct on_demand mapping took keyboard focus while the overview was interactive"
  exit 1
fi

advance_keyboard top-focused
await_events "$TOP2_LOG" 'keyboard-enter keys=0' 1 "the upper top layer"
await_events "$TOP2_LOG" 'keyboard-key code=17 state=1' 1 "the upper top layer"
await_events "$TOP2_LOG" 'keyboard-key code=17 state=0' 1 "the upper top layer"
sync_layers top-focused
if [[ $(events "$TOP_LOG" keyboard-enter) != 0 || $(events "$TOP_LOG" keyboard-key) != 0 ]]; then
  echo "the lower top layer took focus above the upper matching top layer"
  exit 1
fi
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 5 || $(events "$OVERLAY_LOG" 'keyboard-key code=17') != 0 ]]; then
  echo "the non-matching overlay layer received top-layer typing: $(tr '\n' '|' < "$OVERLAY_LOG")"
  exit 1
fi

printf 'unmap gone\n' >&"$top2_fd"
await_events "$TOP2_LOG" keyboard-leave 1 "the unmapped upper top layer"
advance_keyboard top-next
await_events "$TOP_LOG" 'keyboard-enter keys=0' 1 "the lower top layer"
await_events "$TOP_LOG" 'keyboard-key code=18 state=1' 1 "the lower top layer"
await_events "$TOP_LOG" 'keyboard-key code=18 state=0' 1 "the lower top layer"
sync_layer "$overlay_fd" "$OVERLAY_LOG" top-next-overlay
if [[ $(events "$TOP2_LOG" 'keyboard-key code=18') != 0 ]]; then
  echo "the unmapped top layer received keyboard input"
  exit 1
fi
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != 5 || $(events "$OVERLAY_LOG" 'keyboard-key code=18') != 2 ]]; then
  echo "the non-matching overlay layer received top-layer typing: $(tr '\n' '|' < "$OVERLAY_LOG")"
  exit 1
fi

# With match.layer removed both overlay and top match; overlay is searched before top.
layer_keyboard "$top_fd" "$TOP_LOG" top-drop none
await_events "$TOP_LOG" keyboard-leave 1 "the lower top layer"
layer_keyboard "$top_fd" "$TOP_LOG" top-rearm on-demand
sed -i '/^match.layer = "top"$/d' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
advance_keyboard overlay-priority
await_events "$OVERLAY_LOG" 'keyboard-enter keys=0' 5 "the overlay priority layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=19 state=1' 1 "the overlay priority layer"
await_events "$OVERLAY_LOG" 'keyboard-key code=19 state=0' 1 "the overlay priority layer"
sync_layer "$top_fd" "$TOP_LOG" overlay-priority-top
if [[ $(events "$TOP_LOG" keyboard-enter) != 1 || $(events "$TOP_LOG" 'keyboard-key code=19') != 0 ]]; then
  echo "the top layer beat a matching overlay layer: $(tr '\n' '|' < "$TOP_LOG")"
  exit 1
fi

# Dropping the focused layer and moving the pointer to the other output makes that output's matching surface the
# target for typing.
overlay_leaves=$(events "$OVERLAY_LOG" keyboard-leave)
overlay_enters=$(events "$OVERLAY_LOG" keyboard-enter)
layer_keyboard "$overlay_fd" "$OVERLAY_LOG" overlay-drop-6 none
await_events "$OVERLAY_LOG" keyboard-leave "$((overlay_leaves + 1))" "the overlay layer before moving outputs"
"$POINTER" 1280 720 output HEADLESS-2 move 100 100 > /dev/null 2>&1
"$UMBRIEL" settle > /dev/null
advance_keyboard other-output
await_events "$OTHER_LOG" 'keyboard-enter keys=0' 1 "the preferred-output overlay layer"
await_events "$OTHER_LOG" 'keyboard-key code=23 state=1' 1 "the preferred-output overlay layer"
await_events "$OTHER_LOG" 'keyboard-key code=23 state=0' 1 "the preferred-output overlay layer"
sync_layer "$overlay_fd" "$OVERLAY_LOG" other-output-overlay
if [[ $(events "$OVERLAY_LOG" keyboard-enter) != "$overlay_enters" \
  || $(events "$OVERLAY_LOG" 'keyboard-key code=23') != 0 ]]; then
  echo "a surface on the old output kept focus after the pointer moved: $(tr '\n' '|' < "$OVERLAY_LOG")"
  exit 1
fi

# Closing the overview while the focus-on-type layer holds the keyboard keeps existing refocus behavior.
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview false
sync_layer "$other_fd" "$OTHER_LOG" close-focused-other
if [[ $(events "$OTHER_LOG" keyboard-enter) != 1 || $(events "$OTHER_LOG" keyboard-leave) != 0 ]]; then
  echo "closing the overview dropped or re-entered the focused focus-on-type layer: $(tr '\n' '|' < "$OTHER_LOG")"
  exit 1
fi
layer_keyboard "$other_fd" "$OTHER_LOG" other-drop none
await_events "$OTHER_LOG" keyboard-leave 1 "the preferred-output layer after dropping focus to the overview"
layer_keyboard "$other_fd" "$OTHER_LOG" other-rearm on-demand

# An exclusive layer is never a focus-on-type target, even when the overview opened over it.
LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-2 0 overlay-layer keyboard=exclusive \
  < "$UMBRIEL_RUNTIME_DIR/exclusive.fifo" > "$EXCLUSIVE_LOG" 2>&1 &
exec {exclusive_fd}> "$UMBRIEL_RUNTIME_DIR/exclusive.fifo"
await_events "$EXCLUSIVE_LOG" ready 1 "the exclusive overlay layer"
await_events "$EXCLUSIVE_LOG" 'keyboard-enter keys=0' 1 "the exclusive overlay layer mapping"
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true
await_events "$EXCLUSIVE_LOG" keyboard-leave 1 "the exclusive overlay layer when the overview opens"
advance_keyboard exclusive-blocked
sync_layers exclusive
sync_layer "$nonmatch_fd" "$NONMATCH_LOG" exclusive-nonmatch
sync_layer "$other_fd" "$OTHER_LOG" exclusive-other
sync_layer "$exclusive_fd" "$EXCLUSIVE_LOG" exclusive-exclusive
if [[ $(events "$OTHER_LOG" keyboard-enter) != 1 || $(events "$OTHER_LOG" 'keyboard-key code=26') != 0 \
  || $(events "$EXCLUSIVE_LOG" keyboard-enter) != 1 || $(events "$EXCLUSIVE_LOG" 'keyboard-key code=26') != 0 \
  || $(events "$NONE_LOG" keyboard-enter) != 0 || $(events "$NONE_LOG" 'keyboard-key code=26') != 0 \
  || $(events "$NONMATCH_LOG" keyboard-enter) != 0 || $(events "$NONMATCH_LOG" 'keyboard-key code=26') != 0 \
  || $(events "$OVERLAY_LOG" 'keyboard-key code=26') != 0 ]]; then
  echo "an exclusive layer did not stop focus-on-type from taking the keyboard"
  exit 1
fi
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview false
await_events "$EXCLUSIVE_LOG" 'keyboard-enter keys=0' 2 "the exclusive overlay layer after the overview closes"

echo "typing in the overview focuses the matching on-demand layer and forwards the key and modifiers"
