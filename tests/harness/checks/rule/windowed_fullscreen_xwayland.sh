#!/usr/bin/env bash
# harness: xwayland=true
# X11 windowed fullscreen preserves client state and geometry across toggles, remaps and rule changes.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="$UMBRIEL_XWAYLAND_FOCUS_CLIENT"
readonly BASE="$UMBRIEL_RUNTIME_DIR/x11-rule-base.toml"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
CONFIG
cp "$UMBRIEL_CONFIG" "$BASE"
policy() {
  cat "$BASE" > "$UMBRIEL_CONFIG"
  cat >> "$UMBRIEL_CONFIG" <<CONFIG

[[window_rule]]
match.app_id = "^windowed-rule-player$"
windowed_fullscreen = $1

[[window_rule]]
match.title = "^x11-rule-real$"
windowed_fullscreen = false

[[window_rule]]
match.title = "^x11-rule-default-real$"
default_fullscreen = true
CONFIG
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle
}
window() { window_by_title "$title"; }
expect() {
  "$UMBRIEL" settle > /dev/null
  local state
  state=$(window)
  if ! jq -e "$1" <<< "$state" > /dev/null; then
    echo "$title expected $1: $state; $(cat "$client_log")"
    exit 1
  fi
}
query() {
  local command=$1 expected=$2 before
  before=$(events "$client_log" "$expected\$")
  printf '%s\n' "$command" >&"$control_fd"
  await_lines "$client_log" "$expected\$" "$((before + 1))"
}
request() {
  local before pattern='fullscreen-state-updated$'
  # Xwayland filters a request that repeats its current state, so that case has no property acknowledgement.
  [[ ${2:-changed} == unchanged ]] && pattern="fullscreen-requested=$1\$"
  before=$(events "$client_log" "$pattern")
  printf 'fullscreen %s\n' "$1" >&"$control_fd"
  await_lines "$client_log" "$pattern" "$((before + 1))"
}
spawn() {
  title=$1
  client_log="$UMBRIEL_RUNTIME_DIR/$title.log"
  local fifo="$UMBRIEL_RUNTIME_DIR/$title.ctl"
  mkfifo "$fifo"
  exec {control_fd}<>"$fifo"
  env APP_ID="$2" "${@:3}" "$CLIENT" "$title" <&"$control_fd" > "$client_log" 2>&1 &
  await_window "$title"
  # Mapping is visible over IPC before Xwayland finishes placing and activating the client.
  await_lines "$client_log" "focus in window=$title\$" 1
}
"$UMBRIEL" msg config-reload > /dev/null
spawn windowed-video-x11 windowed-video-x11
expect '.fullscreen == false and .windowed_fullscreen == false'
# The 480px fixture is centered in the 1280x720 output with 10px vertical gaps.
# Do not sample the compositor's box while Xwayland is still committing its initial resize.
tile='400 10 480 700'
query geometry "geometry=$tile"
"$UMBRIEL" msg window-toggle-windowed-fullscreen > /dev/null
expect '.windowed_fullscreen and (.fullscreen | not)'
query fullscreen fullscreen=true
query geometry "geometry=$tile"

# Reasserting the role on activation must retain the client-facing fullscreen atom.
"$UMBRIEL_UNMAP_CLIENT" x11-focus-neighbour > "$UMBRIEL_RUNTIME_DIR/neighbour.log" 2>&1 &
await_window x11-focus-neighbour
"$UMBRIEL" settle > /dev/null
window_by_title x11-focus-neighbour | jq -e '.active' > /dev/null
"$UMBRIEL" msg window-focus-warp "$(window | jq -r .id)" > /dev/null
"$UMBRIEL" settle
query fullscreen fullscreen=true

request false
expect '(.windowed_fullscreen | not) and (.fullscreen | not)'
query fullscreen fullscreen=false
request true
expect '.fullscreen and (.windowed_fullscreen | not)'
query fullscreen fullscreen=true
request false
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'

"$UMBRIEL" msg window-toggle-windowed-fullscreen > /dev/null
expect '.windowed_fullscreen and (.fullscreen | not)'
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect '.fullscreen and (.windowed_fullscreen | not)'
query fullscreen fullscreen=true
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'
query fullscreen fullscreen=false

"$UMBRIEL" msg window-toggle-windowed-fullscreen > /dev/null
expect '.windowed_fullscreen and (.fullscreen | not)'
printf 'unmap\n' >&"$control_fd"
await_window_closed "$title"
printf 'map\n' >&"$control_fd"
await_window "$title"
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'
query fullscreen fullscreen=false

# Rule scenarios start with an empty workspace so the opening tile has the same geometry as before.
printf 'unmap\n' >&"$control_fd"
await_window_closed "$title"
"$UMBRIEL" msg window-close "$(window_by_title x11-focus-neighbour | jq -r .id)" > /dev/null
await_window_closed x11-focus-neighbour

policy true
spawn x11-rule-video windowed-rule-player REQUEST_FULLSCREEN=1
expect '.windowed_fullscreen and (.fullscreen | not) and .h == 700 and .w < 1280'
query fullscreen fullscreen=true
query geometry "geometry=$(window | jq -r '"\(.x) \(.y) \(.w) \(.h)"')"
request false
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'
query fullscreen fullscreen=false
request true
expect '.windowed_fullscreen and (.fullscreen | not)'

"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect '.fullscreen and (.windowed_fullscreen | not)'
request true unchanged
expect '.fullscreen and (.windowed_fullscreen | not)'
query geometry 'geometry=0 0 1280 720'
request false
expect '.fullscreen and (.windowed_fullscreen | not)'
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'
request true
expect '.windowed_fullscreen and (.fullscreen | not)'

policy false
expect '.windowed_fullscreen and (.fullscreen | not)'
request false
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'
request true
expect '.fullscreen and (.windowed_fullscreen | not)'
request false
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'
policy true
expect '(.fullscreen | not) and (.windowed_fullscreen | not)'
request true
expect '.windowed_fullscreen and (.fullscreen | not)'

workspace=1
for title in x11-rule-real x11-rule-unmatched x11-rule-default-real; do
  workspace=$((workspace + 1))
  "$UMBRIEL" msg workspace-switch --index "$workspace" > /dev/null
  app=windowed-rule-player
  [[ $title == x11-rule-unmatched ]] && app=other-player
  spawn "$title" "$app" REQUEST_FULLSCREEN=1
  expect '.fullscreen and (.windowed_fullscreen | not)'
  query fullscreen fullscreen=true
  query geometry 'geometry=0 0 1280 720'
done

echo 'X11 windowed fullscreen preserves geometry, focus and remap state and obeys initial/later rules, overrides and reloads'
