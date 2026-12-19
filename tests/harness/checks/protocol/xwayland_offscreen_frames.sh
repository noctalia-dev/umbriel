#!/usr/bin/env bash
# harness: xwayland=true
# An X11 window scrolled off every output on the active workspace keeps the background frame-callback tick: X11 has no
# suspended state, and without callbacks Xwayland completes each synchronous Present only on its one-second fallback,
# which stalls clients that pace all their drawing on one window (Steam's in-game overlay waits on its hidden main
# window). A native window scrolled off the same way still gets no callbacks, as before.
set -euo pipefail

readonly X_CLIENT="${UMBRIEL_XWAYLAND_PRESENT_CLIENT:-./build-debug/tests/xwayland-present-client}"
readonly NATIVE_CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly X_LOG="$UMBRIEL_RUNTIME_DIR/xpresent.log"
readonly NATIVE_LOG="$UMBRIEL_RUNTIME_DIR/native.log"

if [[ ! -x $X_CLIENT || -z ${DISPLAY:-} ]]; then
  echo "the Xwayland present helper or private DISPLAY is not available"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[layout.scrolling]
default_extent_fraction = 1.0
center_focused = "never"
EOF
"$UMBRIEL" msg config-reload > /dev/null

windows_json() { "$UMBRIEL" windows --json; }

wait_for_windows() {
  for _ in $(seq 80); do
    [[ $(windows_json | jq 'length') == "$1" ]] && return 0
    sleep 0.1
  done
  echo "expected $1 windows, got: $(windows_json)"
  exit 1
}

# Completed presents whose timestamp falls in [from, to) milliseconds of the client's clock.
completions_between() {
  awk -v from="$1" -v to="$2" '$1 == "complete" && $4 >= from && $4 < to { n++ } END { print n + 0 }' "$X_LOG"
}

last_completion_ms() {
  awk '$1 == "complete" { t = $4 } END { print t + 0 }' "$X_LOG"
}

# Counts the presents completed over the next two seconds.
measure_two_seconds() {
  local from
  from=$(last_completion_ms)
  sleep 2 # real time: counts the presents Xwayland completes per wall-clock second
  completions_between "$((from + 1))" "$((from + 2001))"
}

mkfifo "$UMBRIEL_RUNTIME_DIR/xpresent.fifo" "$UMBRIEL_RUNTIME_DIR/native.fifo"
"$X_CLIENT" xpresent 400 300 < "$UMBRIEL_RUNTIME_DIR/xpresent.fifo" > "$X_LOG" 2>&1 &
exec {x_fd}> "$UMBRIEL_RUNTIME_DIR/xpresent.fifo"
wait_for_windows 1

for _ in $(seq 50); do
  grep -q '^complete ' "$X_LOG" && break
  sleep 0.1
done
"$UMBRIEL" settle
shown=$(measure_two_seconds)
if ((shown < 40)); then
  echo "the shown X11 window completed only $shown presents in 2 s: $(tail -n 5 "$X_LOG" | tr '\n' '|')"
  exit 1
fi
mode=$(awk '$1 == "complete" { m = $3 } END { print m }' "$X_LOG")

# A native control column, then an opaque full-width column that scrolls both earlier columns off the output.
REPAINT_ON_STDIN=1 "$NATIVE_CLIENT" native 400 300 < "$UMBRIEL_RUNTIME_DIR/native.fifo" > "$NATIVE_LOG" 2>&1 &
exec {native_fd}> "$UMBRIEL_RUNTIME_DIR/native.fifo"
wait_for_windows 2
OPAQUE_BUFFER=1 "$NATIVE_CLIENT" cover 400 300 > "$UMBRIEL_RUNTIME_DIR/cover.log" 2>&1 &
wait_for_windows 3
"$UMBRIEL" settle

for title in xpresent native; do
  if [[ $(windows_json | jq -r --arg t "$title" '.[] | select(.title == $t) | .visible') != true ]]; then
    echo "$title should stay on the active workspace, only scrolled off the output: $(windows_json)"
    exit 1
  fi
done
# The cover fills the viewport, so a column that ends where it starts is off the output.
if ! windows_json | jq -e '(.[] | select(.title == "cover")) as $c
    | [.[] | select(.title == "xpresent" or .title == "native") | .x + .w <= $c.x] | length == 2 and all' > /dev/null; then
  echo "both earlier columns should be scrolled off the output: $(windows_json | jq -c '[.[] | {title, x, y, w, h}]')"
  exit 1
fi

offscreen=$(measure_two_seconds)
if ((offscreen < 8)); then
  echo "the X11 window scrolled off the output completed only $offscreen presents in 2 s (shown: $shown, mode $mode);" \
    "Xwayland fell back to its one-second timer because no frame callbacks arrived"
  exit 1
fi

# The native control asks for one frame callback and must not get it while it is scrolled off the output.
before=$(grep -c '^repainted ' "$NATIVE_LOG" || true)
printf R >&"$native_fd"
sleep 1 # real time: a frame callback must not arrive within a whole keepalive period and more
after=$(grep -c '^repainted ' "$NATIVE_LOG" || true)
if ((after != before)); then
  echo "the native window scrolled off the output received a frame callback: $(< "$NATIVE_LOG")"
  exit 1
fi

# background_render raises the same window from the keepalive to the output refresh rate.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^xpresent$"
background_render = true
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle
ruled=$(measure_two_seconds)
if ((ruled < 60)); then
  echo "with background_render the X11 window scrolled off the output completed only $ruled presents in 2 s"
  exit 1
fi

echo "the X11 window completed $shown presents in 2 s shown, $offscreen scrolled off the output ($mode), and" \
  "$ruled with background_render; the native window scrolled off the output got no frame callback"
