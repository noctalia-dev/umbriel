#!/usr/bin/env bash
# harness: xwayland=true
# An override-redirect X11 popup takes X core input focus itself without
# changing wlroots's managed XWM focus record. When that popup unmaps,
# reclaiming focus on the already-activated parent must still re-assert real
# X11 input focus instead of leaving X core focus on PointerRoot/None.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="$UMBRIEL_XWAYLAND_POPUP_CLIENT"
readonly LOG="$UMBRIEL_RUNTIME_DIR/xwayland-reclaim.log"
readonly CONTROL="$UMBRIEL_RUNTIME_DIR/xwayland-reclaim.control"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$CONTROL"
exec {control_fd}<> "$CONTROL"
"$CLIENT" reclaim-popup <&"$control_fd" > "$LOG" 2>&1 &

await_events "$LOG" 'parent=' 1 'parent window id'
popup_id=$(sed -n 's/^ready window=\([0-9]*\)$/\1/p' "$LOG" | tail -1)
parent_hex=$(sed -n 's/^parent=\(0x[0-9a-fA-F]*\)$/\1/p' "$LOG" | tail -1)
if [[ -z $popup_id || -z $parent_hex ]]; then
  echo "missing window IDs in ready output: $(cat "$LOG")"
  exit 1
fi
parent_id=$((parent_hex))

send() { printf '%s\n' "$@" >&"$control_fd"; }

state_seq=0
await_focus() {
  local phase=$1 expected_input=$2 expected_active=$3 last=""
  for _ in $(seq 60); do
    state_seq=$((state_seq + 1))
    local label="${phase}_${state_seq}"
    send "state $label"
    for _ in $(seq 50); do
      last=$(grep "^focus label=$label " "$LOG" | tail -1 || true)
      [[ -n $last ]] && break
      sleep 0.01
    done
    if [[ $last == "focus label=$label input=$expected_input active=$expected_active" ]]; then
      return 0
    fi
    sleep 0.025
  done
  echo "$phase: expected input=$expected_input active=$expected_active, got: $last"
  cat "$LOG"
  return 1
}

# Map and focus the managed parent X11 window.
send "parent-map"
await_window xwayland-popup-parent
"$UMBRIEL" settle > /dev/null
await_focus initial "$parent_id" "$parent_id"

# Case 1: override-redirect window that takes Wayland keyboard focus (type normal).
send "override true" "type normal" "map"
await_events "$LOG" 'mapped$' 1 'normal OR popup mapped'
"$UMBRIEL" settle > /dev/null
send "focus"
await_events "$LOG" 'done focus$' 1 'normal OR popup focus'
await_focus popup-normal "$popup_id" "$parent_id"

send "unmap"
await_events "$LOG" 'unmapped$' 1 'normal OR popup unmapped'
"$UMBRIEL" settle > /dev/null
await_focus reclaimed-normal "$parent_id" "$parent_id"

# Case 2: override-redirect popup menu (type popup) that does not take Wayland
# keyboard focus, yet claims X11 core focus itself via XSetInputFocus.
send "type popup" "map"
await_events "$LOG" 'mapped$' 2 'popup menu mapped'
"$UMBRIEL" settle > /dev/null
send "focus"
await_events "$LOG" 'done focus$' 2 'popup menu focus'
await_focus popup-menu "$popup_id" "$parent_id"

# Updating window metadata on an open popup triggers refreshFocusPolicy; it must
# not pull X11 focus back to the parent while the popup is still mapped.
send "type dropdown"
await_events "$LOG" 'done type dropdown$' 1 'popup type update'
"$UMBRIEL" settle > /dev/null
await_focus popup-still-focused "$popup_id" "$parent_id"

send "unmap"
await_events "$LOG" 'unmapped$' 2 'popup menu unmapped'
"$UMBRIEL" settle > /dev/null
await_focus reclaimed-menu "$parent_id" "$parent_id"

echo "X11 window reclaims core input focus after override-redirect popups unmap"
