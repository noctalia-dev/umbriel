#!/usr/bin/env bash
# `match.initial_title` keeps matching the title a window mapped with. When a popup replaces its generic title, the
# opening rule for ordinary windows must not claim it, and the popup's dynamic rule must stay applied.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[appearance.title_bar]
mode = "off"

[[window_rule]]
match.app_id = "^initial-title$"
match.initial_title = "^(?!Untitled - Browser$).*- Browser$"
default_maximize = true

[[window_rule]]
match.app_id = "^initial-title$"
match.initial_title = "^Untitled - Browser$"
default_floating = true
title_bar = "forced"

# The first title set after mapping re-checks opening rules only when some rule matches the current title.
[[window_rule]]
match.app_id = "^initial-title$"
match.title = "^Sign in - Browser$"
default_pinned = true
EOC
"$UMBRIEL" msg config-reload > /dev/null

await_window() {
  local filter=$1 message=$2 windows=
  for _ in $(seq 80); do
    windows=$("$UMBRIEL" windows --json)
    jq -e "any(.[]; $filter)" <<< "$windows" > /dev/null && return 0
    sleep 0.05
  done
  echo "$message: $windows"
  return 1
}

APP_ID=initial-title "$CLIENT" "News - Browser" 480 300 > "$UMBRIEL_RUNTIME_DIR/window.log" 2>&1 &
await_window '.title == "News - Browser" and .maximized and (.floating | not) and (.title_bar | not)' \
  "ordinary window did not open maximized" || exit 1

mkfifo "$UMBRIEL_RUNTIME_DIR/popup-control"
exec {popup_fd}<>"$UMBRIEL_RUNTIME_DIR/popup-control"
APP_ID=initial-title TITLE_AFTER_MAP="Sign in - Browser" \
  "$CLIENT" "Untitled - Browser" 480 300 <&"$popup_fd" > "$UMBRIEL_RUNTIME_DIR/popup.log" 2>&1 &
await_window '.title == "Untitled - Browser" and .floating and .title_bar and (.maximized | not) and (.pinned | not)' \
  "popup did not open floating with a title bar" || exit 1

# The pin proves the opening rules were re-checked.
printf 't' >&"$popup_fd"
await_window '.title == "Sign in - Browser" and .pinned' "new title did not re-check the opening rules" || exit 1
"$UMBRIEL" settle
await_window '.title == "Sign in - Browser" and .initial_title == "Untitled - Browser"
  and .floating and .title_bar and (.maximized | not)' \
  "retitled popup did not keep the rules of its initial title" || exit 1

echo "the retitled popup kept its floating state and title bar, and stayed unmaximized"
