#!/usr/bin/env bash
# harness: outputs=2
# A toplevel learns the fractional scale of the output it opens on before its first configure, so a client that derives
# its size from that scale never presents at another output's scale first. A dialog that attaches to its parent opens on
# the parent's output, whichever output has focus.
set -euo pipefail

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

window() { "$UMBRIEL" windows --json | jq -r --arg title "$1" ".[] | select(.title == \$title) | .$2"; }

wait_for_window() {
  for _ in $(seq 100); do
    [[ -n $(window "$1" id) ]] && return 0
    sleep 0.05
  done
  echo "$1 never mapped: $("$UMBRIEL" windows --json)"
  exit 1
}

expect_only_scale() {
  local title=$1 output=$2 expected=$3
  local log="$UMBRIEL_RUNTIME_DIR/$title.log" first scales
  "$CLIENT" "$title" 300 200 > "$log" 2>&1 &
  wait_for_window "$title"
  "$UMBRIEL" settle
  if [[ $(window "$title" output) != "$output" ]]; then
    echo "$title opened on $(window "$title" output), expected $output"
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
wait_for_window opening-parent
for _ in $(seq 100); do
  TRANSIENT_FOREIGN_HANDLE=$(sed -n 's/^exported handle=//p' "$PARENT_LOG")
  [[ -n $TRANSIENT_FOREIGN_HANDLE ]] && break
  sleep 0.05
done
if [[ -z $TRANSIENT_FOREIGN_HANDLE ]]; then
  echo "the parent never received its xdg-foreign handle: $(cat "$PARENT_LOG")"
  exit 1
fi
export TRANSIENT_FOREIGN_HANDLE

# Focus the other output, so an unattached window opens there.
"$UMBRIEL" msg window-focus "$(window opening-scale-2 id)" > /dev/null
expect_only_scale opening-attached HEADLESS-1 120
"$UMBRIEL" msg window-focus "$(window opening-scale-2 id)" > /dev/null
expect_only_scale opening-detached HEADLESS-2 180
