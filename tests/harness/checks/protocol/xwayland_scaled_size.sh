#!/usr/bin/env bash
# harness: xwayland=native
# At a fractional scale an X11 size does not always survive the trip through layout units. A floating client must
# get exactly the pixels it asked for, before and after it maps, or one that insists on them asks forever.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output.HEADLESS-1]
scale = 1.25
[[window_rule]]
match.title = "^scaled-size$"
default_floating = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

readonly LOG="$UMBRIEL_RUNTIME_DIR/scaled-size.log"
readonly CONTROL="$UMBRIEL_RUNTIME_DIR/scaled-size.control"
mkfifo "$CONTROL"
exec {control_fd}<> "$CONTROL"
"$UMBRIEL_XWAYLAND_POPUP_CLIENT" scaled-size <&"$control_fd" > "$LOG" 2>&1 &
await_lines "$LOG" ready 1

send() { printf '%s\n' "$1" >&"$control_fd"; }

expect_size() {
  local label=$1 width=$2 height=$3
  "$UMBRIEL" settle > /dev/null
  send "state $label"
  await_lines "$LOG" "state label=$label " 1
  if ! grep -q "^state label=$label .* w=$width h=$height " "$LOG"; then
    echo "$label: expected ${width}x$height"
    grep "^state label=$label " "$LOG"
    exit 1
  fi
}

# Both lengths round to another pixel at 1.25.
send 'geometry 200 150 362 272'
send map
await_window scaled-size > /dev/null
expect_size initial 362 272

send 'geometry 200 150 372 277'
await_lines "$LOG" 'done geometry' 2
expect_size requested 372 277

send quit
