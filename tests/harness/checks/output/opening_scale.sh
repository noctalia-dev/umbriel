#!/usr/bin/env bash
# harness: outputs=2
# A toplevel learns the fractional scale of the output it opens on before its first configure, so a client that derives
# its size from that scale never presents at another output's scale first. A dialog that attaches to its parent opens on
# the parent's output, whichever output has focus.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_FRACTIONAL_CLIENT:-./build-debug/tests/fractional-client}"
readonly PARENT="${UMBRIEL_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly PARENT_LOG="$UMBRIEL_RUNTIME_DIR/opening-parent.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.0

[output."HEADLESS-2"]
scale = 1.5

[[window_rule]]
match.title = "^opening-"
default_floating = true

[[window_rule]]
match.title = "^opening-(scale-1|parent)$"
default_output = "HEADLESS-1"

[[window_rule]]
match.title = "^opening-scale-2$"
default_output = "HEADLESS-2"

[[window_rule]]
match.title = "^opening-detached$"
attach_to_parent = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

expect_only_scale() {
  local title=$1 output=$2 expected=$3
  local log="$UMBRIEL_RUNTIME_DIR/$title.log" opened first scales
  "$CLIENT" "$title" 300 200 > "$log" 2>&1 &
  await_window "$title"
  "$UMBRIEL" settle
  opened=$(window_by_title "$title" | jq -r .output)
  if [[ $opened != "$output" ]]; then
    echo "$title opened on $opened, expected $output"
    exit 1
  fi
  first=$(sed -n 's/^first-configure scale \([0-9]*\)\/120$/\1/p' "$log")
  if [[ $first != "$expected" ]]; then
    echo "$title had scale '$first' at its first configure, expected $expected: $(cat "$log")"
    exit 1
  fi
  scales=$(sed -n 's/^mapped .* scale \([0-9]*\)\/120$/\1/p' "$log" | sort -u | paste -sd' ')
  if [[ $scales != "$expected" ]]; then
    echo "$title presented at scale '$scales', expected only $expected: $(cat "$log")"
    exit 1
  fi
}

expect_only_scale opening-scale-1 HEADLESS-1 120
expect_only_scale opening-scale-2 HEADLESS-2 180

EXPORT_TOPLEVEL=1 "$PARENT" opening-parent > "$PARENT_LOG" 2>&1 &
await_window opening-parent
await_lines "$PARENT_LOG" 'exported handle=' 1
TRANSIENT_FOREIGN_HANDLE=$(sed -n 's/^exported handle=//p' "$PARENT_LOG")
export TRANSIENT_FOREIGN_HANDLE

# Focus the other output, so an unattached window opens there.
other=$(window_by_title opening-scale-2 | jq -r .id)
"$UMBRIEL" msg window-focus "$other" > /dev/null
expect_only_scale opening-attached HEADLESS-1 120
"$UMBRIEL" msg window-focus "$other" > /dev/null
expect_only_scale opening-detached HEADLESS-2 180
