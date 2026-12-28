#!/usr/bin/env bash
# harness: xwayland=true
# _NET_WM_STATE_DEMANDS_ATTENTION marks an unfocused X11 window urgent, independently of the WM_HINTS urgency flag.
# Focusing the window, not unmapping it, removes the state, and a request from the focused window is dropped.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/xwayland_focus_lib.sh"

readonly TITLE=attention-target

wait_urgent() {
  local expected=$1 what=$2 windows
  for _ in $(seq 60); do
    windows=$("$UMBRIEL" windows --json)
    [[ $(jq -r --arg title "$TITLE" '.[] | select(.title == $title) | .urgent' <<< "$windows") == "$expected" ]] && return
    sleep 0.05
  done
  echo "$what: expected urgent=$expected: $windows"
  exit 1
}

# The client asks the X server, so it sees the state as the window manager left it.
wait_attention_cleared() {
  local before
  before=$(events "${X_FOCUS_LOGS[target]}" attention=false)
  for _ in $(seq 60); do
    x_focus_send target attention
    sleep 0.05
    (($(events "${X_FOCUS_LOGS[target]}" attention=false) > before)) && return
  done
  echo "$1 left _NET_WM_STATE_DEMANDS_ATTENTION set: $(cat "${X_FOCUS_LOGS[target]}")"
  exit 1
}

# A focused window's request is granted and dropped again, so the client sees _NET_WM_STATE change. X11 delivers events
# to the window manager in order, so this also shows that everything clients sent earlier has been handled.
request_while_focused() {
  local id=$1 before
  before=$(events "${X_FOCUS_LOGS[$id]}" fullscreen-state-updated)
  x_focus_send "$id" 'attention true'
  await_events "${X_FOCUS_LOGS[$id]}" fullscreen-state-updated "$((before + 1))" "the focused window's request"
}

x_focus_fixture_config
x_focus_start target "$TITLE" passive
eis_wait_active "$TITLE"
x_focus_start other attention-other passive
eis_wait_active attention-other
wait_urgent false "an idle window"

x_focus_send target 'attention true'
wait_urgent true "requesting attention"
x_focus_send target 'attention false'
wait_urgent false "withdrawing the request"

# Either source keeps the window urgent while the other is withdrawn.
x_focus_send target 'attention true'
wait_urgent true "requesting attention again"
x_focus_send target 'urgent true'
x_focus_send target 'urgent false'
x_focus_send target attention
await_events "${X_FOCUS_LOGS[target]}" attention=true 1 "the attention state without WM_HINTS urgency"
request_while_focused other
wait_urgent true "the attention state without WM_HINTS urgency"
x_focus_send target 'urgent true'
x_focus_send target 'attention false'
wait_attention_cleared "withdrawing the request with WM_HINTS urgency set"
"$UMBRIEL" settle > /dev/null
wait_urgent true "WM_HINTS urgency without the attention state"
x_focus_send target 'urgent false'
wait_urgent false "withdrawing both"

# Unmapping is not focus: a window that returns without focus still asks for attention.
cat >> "$UMBRIEL_CONFIG" <<CONFIG

[[window_rule]]
match.title = "^$TITLE\$"
default_focused = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
x_focus_send target 'attention true'
wait_urgent true "requesting attention before unmapping"
x_focus_send target unmap
x_focus_wait_unmapped "$TITLE"
x_focus_send target map
eis_wait_window "$TITLE"
wait_urgent true "remapping without focus"
"$UMBRIEL" msg window-focus "$(x_focus_id "$TITLE")" > /dev/null
eis_wait_active "$TITLE"
wait_urgent false "focusing the window"
wait_attention_cleared "focusing the window"

request_while_focused target
wait_attention_cleared "a request from the focused window"
wait_urgent false "a request from the focused window"

echo "X11 attention requests mark unfocused windows urgent and end with focus"
