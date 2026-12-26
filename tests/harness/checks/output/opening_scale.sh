#!/usr/bin/env bash
# harness: outputs=2
# A toplevel learns the fractional scale of the output it opens on before its first configure, so a client that derives
# its size from that scale never presents at another output's scale first.
set -euo pipefail

readonly CLIENT="${UMBRIEL_FRACTIONAL_CLIENT:-./build-debug/tests/fractional-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.0

[output."HEADLESS-2"]
scale = 1.5

[[window_rule]]
match.title = "^opening-scale-"
default_floating = true

[[window_rule]]
match.title = "^opening-scale-1$"
default_output = "HEADLESS-1"

[[window_rule]]
match.title = "^opening-scale-2$"
default_output = "HEADLESS-2"
EOF
"$UMBRIEL" msg config-reload > /dev/null

expect_only_scale() {
  local title=$1 expected=$2
  local log="$UMBRIEL_RUNTIME_DIR/$title.log" scales
  "$CLIENT" "$title" 400 300 > "$log" 2>&1 &
  for _ in $(seq 100); do
    "$UMBRIEL" windows --json | jq -e --arg title "$title" 'any(.[]; .title == $title)' > /dev/null && break
    sleep 0.05
  done
  "$UMBRIEL" settle
  scales=$(sed -n 's/^mapped .* scale \([0-9]*\)\/120$/\1/p' "$log" | sort -u | paste -sd' ')
  if [[ $scales != "$expected" ]]; then
    echo "$title presented at scale '$scales', expected only $expected: $(cat "$log")"
    exit 1
  fi
}

expect_only_scale opening-scale-1 120
expect_only_scale opening-scale-2 180
