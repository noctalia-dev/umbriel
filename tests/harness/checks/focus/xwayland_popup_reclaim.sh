#!/usr/bin/env bash
# harness: xwayland=true
# An override-redirect X11 popup takes X core input focus itself without
# changing wlroots's managed XWM focus record. When that popup unmaps,
# reclaiming focus on the already-activated parent must still re-assert real
# X11 input focus instead of leaving X core focus on PointerRoot/None. Popups
# that are still open keep the focus they claimed, and focus the client moved
# to a managed window itself is left alone until it leaves X11.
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
"$CLIENT" xwayland-reclaim-second <&"$control_fd" > "$LOG" 2>&1 &

await_events "$LOG" 'parent=' 1 'parent window id'
submenu_id=$(sed -n 's/^submenu=\([0-9]*\)$/\1/p' "$LOG" | tail -1)
popup_id=$(sed -n 's/^ready window=\([0-9]*\)$/\1/p' "$LOG" | tail -1)
parent_hex=$(sed -n 's/^parent=\(0x[0-9a-fA-F]*\)$/\1/p' "$LOG" | tail -1)
if [[ -z $popup_id || -z $submenu_id || -z $parent_hex ]]; then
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
await_events "$LOG" 'mapped$' 2 'normal OR popup mapped'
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
await_events "$LOG" 'mapped$' 3 'popup menu mapped'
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

# Runs one command and waits for the client to report it done and the compositor to go idle.
done_count() { grep -cxF "done $1" "$LOG" || true; }
step() {
  local before
  before=$(done_count "$1")
  send "$1"
  await_events "$LOG" "done $1\$" "$((before + 1))" "$1"
  "$UMBRIEL" settle > /dev/null
}

parent_window=$(window_by_title xwayland-popup-parent | jq -r .id)

for type in normal popup; do
  # Case 3: focusing the parent again while its menu is open leaves X focus on the menu.
  step "type $type"
  step map
  step focus
  await_focus "$type-menu" "$popup_id" "$parent_id"
  "$UMBRIEL" msg window-focus "$parent_window" > /dev/null
  "$UMBRIEL" settle > /dev/null
  await_focus "$type-menu-refocused" "$popup_id" "$parent_id"

  # Case 4: the client returns focus to the menu, then closes the submenu.
  step "submenu-map $type"
  step submenu-focus
  await_focus "$type-submenu" "$submenu_id" "$parent_id"
  step focus
  step submenu-unmap
  await_focus "$type-submenu-closed" "$popup_id" "$parent_id"

  # Case 5: the submenu closes first. X parks focus on PointerRoot (1) until the client focuses the menu.
  step "submenu-map $type"
  step submenu-focus
  await_focus "$type-submenu-again" "$submenu_id" "$parent_id"
  step submenu-unmap
  await_focus "$type-submenu-closed-first" 1 "$parent_id"
  step focus
  await_focus "$type-menu-focused-again" "$popup_id" "$parent_id"

  # Case 6: the client hands focus back before closing the menu, so closing it must not flap the parent's focus.
  step parent-focus
  await_focus "$type-handed-back" "$parent_id" "$parent_id"
  send "sync $type-handed-back"
  await_events "$LOG" "synced $type-handed-back\$" 1 'focus events before the menu closes'
  before=$(events "$LOG" 'parent focus-')
  step unmap
  send "sync $type-closed"
  await_events "$LOG" "synced $type-closed\$" 1 'focus events after the menu closes'
  await_focus "$type-menu-closed" "$parent_id" "$parent_id"
  after=$(events "$LOG" 'parent focus-')
  if ((after != before)); then
    echo "$type: closing a menu that no longer held focus sent the parent $((after - before)) focus events"
    cat "$LOG"
    exit 1
  fi
done

# Case 7: the client moves focus from a popup to its other managed window. Closing the popup leaves it there.
step "override false"
step "type normal"
step map
await_window xwayland-reclaim-second
"$UMBRIEL" msg window-focus "$parent_window" > /dev/null
"$UMBRIEL" settle > /dev/null
await_focus second-parent "$parent_id" "$parent_id"
step "submenu-map popup"
step submenu-focus
await_focus second-popup "$submenu_id" "$parent_id"
step focus
await_focus second-focused "$popup_id" "$popup_id"
step submenu-unmap
await_focus second-kept "$popup_id" "$popup_id"

focus_window() {
  "$UMBRIEL" msg window-focus "$(window_by_title "$1" | jq -r .id)" > /dev/null
  "$UMBRIEL" settle > /dev/null
}

# The compositor focuses the parent, then the client moves focus to its second window, which only wlroots records.
client_moves_focus() {
  focus_window xwayland-popup-parent
  await_focus "$1-parent" "$parent_id" "$parent_id"
  step focus
  await_focus "$1-second" "$popup_id" "$popup_id"
}

# Case 8: a popup that opens after that move gives focus to the window holding the seat, not to PointerRoot.
client_moves_focus popup-after-move
step "submenu-map popup"
step submenu-focus
await_focus popup-after-move-open "$submenu_id" "$popup_id"
step submenu-unmap
await_focus popup-after-move-closed "$parent_id" "$parent_id"

# Case 9: leaving X11 for an empty workspace releases the focus the client moved.
client_moves_focus empty-workspace
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle > /dev/null
await_focus empty-workspace-left 0 0
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" settle > /dev/null

# Case 10: after a native window had the keyboard, the second window takes real X focus again.
"$UMBRIEL_SEAT_LOG_CLIENT" xwayland-reclaim-native > "$UMBRIEL_RUNTIME_DIR/xwayland-reclaim-native.log" 2>&1 &
await_window xwayland-reclaim-native
client_moves_focus native
focus_window xwayland-reclaim-native
await_focus native-focused 0 0
focus_window xwayland-reclaim-second
await_focus native-left "$popup_id" "$popup_id"

echo "X11 window reclaims core input focus once its last override-redirect popup unmaps"
