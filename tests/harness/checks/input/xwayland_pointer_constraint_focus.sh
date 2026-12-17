#!/usr/bin/env bash
# harness: xwayland=true
# A managed X11 transient dialog is its own window boundary for pointer
# constraints: focusing it releases its parent game's Xwayland pointer lock,
# and hovering the game while the dialog holds the keyboard must not
# re-activate the lock. Returning focus re-activates the same persistent lock.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="$UMBRIEL_XWAYLAND_DIALOG_CLIENT"
readonly POINTER="$UMBRIEL_POINTER_CLIENT"
readonly LOG="$UMBRIEL_RUNTIME_DIR/xwayland-constraint.log"
readonly CONTROL="$UMBRIEL_RUNTIME_DIR/xwayland-constraint.control"
readonly PARENT=xwayland-dialog-parent
readonly CHILD=xwayland-dialog-child
windows() { "$UMBRIEL" windows --json; }
window() { windows | jq -c --arg title "$1" '.[] | select(.title == $title)'; }
send_client() { printf '%s\n' "$@" >&"$control_fd"; }

wait_window() {
  for _ in $(seq 200); do
    [[ -n $(window "$1") ]] && return 0
    sleep 0.025
  done
  echo "$1 did not map: $(windows)"
  cat "$LOG"
  return 1
}

wait_active() {
  local title=$1 phase=$2
  for _ in $(seq 200); do
    if [[ $(windows | jq -r '.[] | select(.active) | .title') == "$title" ]]; then return 0; fi
    sleep 0.025
  done
  echo "$phase: expected $title active, got: $(windows)"
  cat "$LOG"
  return 1
}

pointer_query() {
  local label=$1 count
  count=$(events "$LOG" "pointer label=$label ")
  send_client "pointer $label"
  await_events "$LOG" "pointer label=$label " "$((count + 1))" 'pointer query'
  grep "^pointer label=$label " "$LOG" | tail -1 | sed -E 's/.* x=([-0-9]+) y=([-0-9]+).*/\1 \2/'
}

pointer_at() {
  local label=$1 x y
  for attempt in $(seq 100); do
    read -r x y < <(pointer_query "probe_${label}_${attempt}")
    if [[ $x == "$2" && $y == "$3" ]]; then return 0; fi
    sleep 0.025
  done
  echo "$label: expected pointer at $2,$3, got $x,$y: $(tail -10 "$LOG")"
  return 1
}

pointer_stays() {
  local label=$1 expected_x=$2 expected_y=$3 attempt x y
  for attempt in $(seq 20); do
    read -r x y < <(pointer_query "stay_${label}_${attempt}")
    if [[ $x != "$expected_x" || $y != "$expected_y" ]]; then
      echo "$label: expected pointer to stay at $expected_x,$expected_y, got $x,$y"
      return 1
    fi
    sleep 0.025
  done
}

wait_lock() {
  local label=$1 attempt before_x before_y target_x after_x after_y
  for attempt in $(seq 200); do
    read -r before_x before_y < <(pointer_query "lock_${label}_${attempt}_before")
    target_x=$((before_x == x0 ? x1 : x0))
    "$POINTER" 1280 720 move "$target_x" "$y_coord" > /dev/null
    "$UMBRIEL" settle > /dev/null
    read -r after_x after_y < <(pointer_query "lock_${label}_${attempt}_after")
    if [[ $after_x == "$before_x" && $after_y == "$before_y" ]]; then
      printf -v "$label" '%s' "$after_x"
      return 0
    fi
    sleep 0.025
  done
  echo "$label: the pointer never became locked: $(tail -10 "$LOG")"
  return 1
}

wait_unlock() {
  local label=$1 target_x=$2 attempt x current_y
  "$POINTER" 1280 720 move "$target_x" "$y_coord" > /dev/null
  "$UMBRIEL" settle > /dev/null
  for attempt in $(seq 100); do
    read -r x current_y < <(pointer_query "unlock_${label}_${attempt}")
    if [[ $x == "$target_x" && $current_y == "$y_coord" ]]; then return 0; fi
    sleep 0.025
  done
  echo "$label: lock did not release; expected pointer at $target_x,$y_coord, got $x,$current_y"
  return 1
}

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[input.focus]
follows_mouse = "sloppy"
hover_raises = false

[[window_rule]]
match.app_id = "^UmbrielXwaylandDialog$"
opacity = 1.0
blur = false

[[window_rule]]
match.title = "^xwayland-dialog-parent$"
default_maximize = true

[[window_rule]]
match.title = "^xwayland-dialog-child$"
default_floating = true
default_floating_size_px = { width = 480, height = 320 }
default_position = { x = 400, y = 200, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$CONTROL"
exec {control_fd}<> "$CONTROL"
"$CLIENT" <&"$control_fd" > "$LOG" 2>&1 &
wait_window "$PARENT"
wait_active "$PARENT" 'initial parent'
"$UMBRIEL" settle > /dev/null
read -r px py pw ph < <(window "$PARENT" | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
parent_id=$(window "$PARENT" | jq -r .id)
y_coord=$((py + ph / 2))
x0=$((px + 40))
x1=$((x0 + 20))
x2=$((x1 + 20))
x3=$((x2 + 20))

"$POINTER" 1280 720 move "$x0" "$y_coord" > /dev/null
pointer_at 'initial' "$x0" "$y_coord"

# With the game focused and hovered, its hidden-cursor X11 grab requests a
# Wayland pointer lock through Xwayland. The compositor activates it and the
# pointer stops following motion.
send_client lock
await_events "$LOG" 'lock-requested$' 1 'lock request'
"$UMBRIEL" settle > /dev/null
frozen_x=
wait_lock frozen_x
[[ $frozen_x == "$x0" || $frozen_x == "$x1" ]] || {
  echo "the lock engaged at an unexpected pointer position: $frozen_x,$y_coord"
  exit 1
}

# Mapping and focusing the managed X11 transient dialog must release the
# parent's lock even though the pointer stays over the parent.
send_client map-dialog
wait_window "$CHILD"
child_id=$(window "$CHILD" | jq -r .id)
"$UMBRIEL" msg window-focus "$child_id" > /dev/null
wait_active "$CHILD" 'dialog focus'
"$UMBRIEL" settle > /dev/null
read -r cx cy cw ch < <(window "$CHILD" | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
if ((y_coord >= cy && y_coord < cy + ch && x3 >= cx && x0 < cx + cw)); then
  echo "fixture geometry does not keep the hover points beside the dialog: parent=$px,$py ${pw}x${ph} child=$cx,$cy ${cw}x${ch}"
  exit 1
fi
release_x=$((frozen_x == x0 ? x1 : x0))
wait_unlock dialog_focus "$release_x"

# Moving inside the game parent while the transient dialog holds the keyboard
# must neither refocus the game nor re-activate its lock.
hover_x=$((release_x == x2 ? x3 : x2))
"$POINTER" 1280 720 move "$hover_x" "$y_coord" > /dev/null
"$UMBRIEL" settle > /dev/null
pointer_at 'hover' "$hover_x" "$y_coord"
wait_active "$CHILD" 'hover over parent'

# The lock is still pending and re-activates when its own window regains focus.
"$UMBRIEL" msg window-focus "$parent_id" > /dev/null
wait_active "$PARENT" 'refocus parent'
"$UMBRIEL" settle > /dev/null
"$POINTER" 1280 720 move "$release_x" "$y_coord" > /dev/null
"$UMBRIEL" settle > /dev/null
pointer_stays 'refocus_parent' "$hover_x" "$y_coord"

# Focusing the dialog releases it again.
"$UMBRIEL" msg window-focus "$child_id" > /dev/null
wait_active "$CHILD" 'second dialog focus'
"$UMBRIEL" settle > /dev/null
wait_unlock second_focus "$release_x"

send_client unlock
await_events "$LOG" 'unlock-requested$' 1 'unlock request'
echo 'Xwayland transient dialogs release and keep released their parent pointer locks'
