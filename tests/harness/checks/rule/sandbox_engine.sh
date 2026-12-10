#!/usr/bin/env bash
# `match.sandbox_engine` selects windows by the sandbox engine of the security context their client connected through.
# A window opened through a restricted socket is styled by the rule naming its engine and not by one naming another;
# a window on the ordinary socket matches neither and reports an empty engine.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly SECURITY_CONTEXT_CLIENT="${UMBRIEL_SECURITY_CONTEXT_CLIENT:-./build-debug/tests/security-context-client}"

if [[ ! -x $CLIENT || ! -x $SECURITY_CONTEXT_CLIENT ]]; then
  echo "required harness clients are not built"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" << 'EOF'

[animation]
enabled = false

[[window_rule]]
match.sandbox_engine = '^org\.umbriel\.harness$'
default_floating = true

[[window_rule]]
match.sandbox_engine = '^org\.flatpak$'
default_pinned = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

field_of() {
  "$UMBRIEL" windows --json | jq -r --arg t "$1" --arg f "$2" '.[] | select(.title == $t) | .[$f]'
}

wait_mapped() {
  local title=$1
  for _ in $(seq 80); do
    [[ -n $(field_of "$title" w) ]] && return 0
    sleep 0.1
  done
  echo "window '$title' never mapped: $(< "$UMBRIEL_RUNTIME_DIR/$title.log")"
  exit 1
}

"$SECURITY_CONTEXT_CLIENT" "$CLIENT" sandboxed-window > "$UMBRIEL_RUNTIME_DIR/sandboxed-window.log" 2>&1 &
wait_mapped sandboxed-window
"$CLIENT" host-window > "$UMBRIEL_RUNTIME_DIR/host-window.log" 2>&1 &
wait_mapped host-window

expect() {
  local title=$1 field=$2 want=$3 why=$4
  local got
  got=$(field_of "$title" "$field")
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

echo "a sandbox_engine rule styled the window of the matching restricted client only"
