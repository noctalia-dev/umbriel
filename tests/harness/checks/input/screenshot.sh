#!/usr/bin/env bash
# The app or drag that owns a press must get its release before the selector takes input.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

dir=$UMBRIEL_RUNTIME_DIR
log=$dir/client.log
cat >> "$UMBRIEL_CONFIG" <<EOF
[animation]
enabled = false
[keybinds]
"Print" = "screenshot-region --pipe 'cat > $dir/crop.part && mv $dir/crop.part $dir/crop.png'"
"Mod+MouseBack" = { release = "screenshot-region --pipe 'cat > /dev/null'" }
"F6" = "screenshot-output missing"
"F7" = { action = "screenshot-output --pipe 'cat > $dir/first.png'", release = "screenshot-window --pipe 'cat > $dir/second.png'" }
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_SEAT_LOG_CLIENT" client > "$log" 2>&1 &
await_window client
"$UMBRIEL" settle > /dev/null

pointer() { "$UMBRIEL_POINTER_CLIENT" 1280 720 "$@"; }
await_size() {
  local size
  for _ in $(seq 200); do
    if [[ -s $1 ]] && size=$("$UMBRIEL_PIXEL_PROBE" "$1" size 2>/dev/null); then
      [[ $size == "$2" ]] || { echo "expected $2 from $1, got $size"; return 1; }
      return 0
    fi
    sleep 0.02
  done
  echo "missing capture $1"
  return 1
}

pointer_hold 1280 720 move 640 360 -- press 272 press 273 tap 99 release 272 mark left hold release 273
await_events "$log" pointer-enter 1
pointer_step left
await_events "$log" 'pointer-button code=272 state=released' 1
pointer_release
await_events "$log" 'pointer-button code=273 state=released' 1
pointer move 120 90 press 272 move 320 230 release 272 tap 28
await_size "$dir/crop.png" 200x140

# Escape can cancel before release. A rejected binding also keeps its key out of the app.
pointer move 640 360 press 272 tap 99 tap 1 release 272 tap 64 tap 30
await_events "$log" 'keyboard-key code=30 state=released' 1
[[ $(events "$log" 'pointer-button code=272 state=pressed') == 2 ]]
[[ $(events "$log" 'pointer-button code=272 state=released') == 2 ]]
if grep -E '^keyboard-key code=(1|28|64|99) ' "$log"; then
  echo 'screenshot keys reached the app'
  exit 1
fi

# Direct captures can both finish with the button held, even when the second arrives during encoding.
pointer_hold 1280 720 move 640 360 press 272 tap 65 -- release 272
await_size "$dir/first.png" 1280x720
read -r width height < <(window_by_title client | jq -r '"\(.w) \(.h)"')
await_size "$dir/second.png" "${width}x${height}"
pointer_release
await_events "$log" 'pointer-button code=272 state=released' 3

# The move keeps Mod and the initiating release. The next drag belongs to the picker.
mv "$dir/crop.png" "$dir/first-crop.png"
pointer move 640 360 mod logo press 272 move 720 380 tap 99 release 272 mod none \
  move 120 90 press 272 move 420 290 release 272 tap 28
await_size "$dir/crop.png" 300x200

# A real data drag still receives motion and the drop after the shortcut.
"$UMBRIEL_DRAG_CLIENT" target drop-target > "$dir/target.log" 2>&1 &
"$UMBRIEL_DRAG_CLIENT" > "$dir/source.log" 2>&1 &
await_lines "$dir/target.log" ready 1
await_lines "$dir/source.log" ready 1
"$UMBRIEL" settle > /dev/null
read -r x y < <(window_by_title drop-target | jq -r '"\(.x + .w/2 | round) \(.y + .h/2 | round)"')
pointer_hold 1280 720 move 32 32 press 272 -- move "$x" "$y" mark target hold release 272
await_lines "$dir/source.log" drag-started 1
"$UMBRIEL" msg screenshot-region --pipe "cat > '$dir/drag.png'" >/dev/null
pointer_step target
await_lines "$dir/target.log" drag-enter 1
pointer_release
await_lines "$dir/target.log" drop-received 1
await_lines "$dir/source.log" drag-finished 1
pointer move 120 90 press 272 move 400 270 release 272 tap 28
await_size "$dir/drag.png" 280x180

# A screenshot shortcut leaves local overlays in place. Escape closes the selector first.
await_window_closed drop-target
for overlay in cheatsheet-open session-quit; do
  "$UMBRIEL" msg "$overlay" > /dev/null
  "$UMBRIEL" settle > /dev/null
  grim "$dir/before.png"
  for shortcut in Print Mod+MouseBack; do
    if [[ $shortcut == Print ]]; then
      pointer tap 99
    else
      pointer mod logo click 275 mod none
    fi
    if "$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null 2>&1; then
      echo "$shortcut did not open the selector over $overlay"
      exit 1
    fi
    pointer tap 1
    "$UMBRIEL" settle > /dev/null
    grim "$dir/after.png"
    cmp "$dir/before.png" "$dir/after.png" || { echo "$shortcut dismissed $overlay"; exit 1; }
  done
  pointer tap 1
done
