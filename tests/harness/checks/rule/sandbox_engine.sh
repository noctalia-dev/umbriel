#!/usr/bin/env bash
# `match.sandbox_engine` selects windows by the sandbox engine of the security context their client connected through.
# A window opened through a restricted socket is styled by the rule naming its engine and not by one naming another;
# a window on the ordinary socket matches neither and reports an empty engine. The rule still protects the close
# animation of a client that disconnects without closing its window.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly SECURITY_CONTEXT_CLIENT="${UMBRIEL_SECURITY_CONTEXT_CLIENT:-./build-debug/tests/security-context-client}"

if [[ ! -x $CLIENT || ! -x $SECURITY_CONTEXT_CLIENT ]]; then
  echo "required harness clients are not built"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" << 'CONFIG'

[animation.windows_in]
enabled = false

[animation.windows_out]
style = "fade"
duration_ms = 5000
curve = "linear"

[[window_rule]]
match.sandbox_engine = '^org\.umbriel\.harness$'
default_floating = true
block_capture = true

[[window_rule]]
match.sandbox_engine = '^org\.flatpak$'
default_pinned = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

"$CLIENT" host-window > "$UMBRIEL_RUNTIME_DIR/host-window.log" 2>&1 &
await_window host-window
# Opened last, so its disconnect moves the focus and resolves its rules again.
FILL_COLOR=0xFFFF00FF "$SECURITY_CONTEXT_CLIENT" "$CLIENT" sandboxed-window 400 300 \
  > "$UMBRIEL_RUNTIME_DIR/sandboxed-window.log" 2>&1 &
await_window sandboxed-window

expect() {
  local title=$1 field=$2 want=$3 why=$4
  local got
  got=$(window_by_title "$title" | jq -r --arg f "$field" '.[$f]')
  if [[ $got != "$want" ]]; then
    echo "$why: '$title' $field is '$got', want '$want'"
    exit 1
  fi
}

expect sandboxed-window sandbox_engine org.umbriel.harness "the restricted client's engine is not reported"
expect sandboxed-window floating true "the rule naming the client's engine did not apply"
expect sandboxed-window pinned false "a rule naming another engine applied"
expect host-window sandbox_engine "" "a client on the ordinary socket reports an engine"
expect host-window floating false "a client outside any security context matched a sandbox_engine rule"
expect host-window pinned false "a client outside any security context matched a sandbox_engine rule"

"$UMBRIEL" settle > /dev/null
"$UMBRIEL" clock-freeze > /dev/null
kill -KILL "$(window_by_title sandboxed-window | jq -r .pid)"
await_window_closed sandboxed-window
"$UMBRIEL" clock-advance 1 > /dev/null
capture_assert_hidden "$UMBRIEL_RUNTIME_DIR/closing.png"

echo "a sandbox_engine rule styled the window of the matching restricted client only, through its disconnect"
