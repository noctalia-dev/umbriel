#!/usr/bin/env bash
# A native window scrolled off its output gets no frame callbacks, until a background_render rule paces it at the
# refresh rate.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/undrawn_frames_lib.sh"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[layout.scrolling]
default_extent_fraction = 1.0
center_focused = "never"

[[window_rule]]
match.title = "^native$"
background_render = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
readonly LOG="$UMBRIEL_RUNTIME_DIR/native.log"
mkfifo "$UMBRIEL_RUNTIME_DIR/native.fifo"
REPAINT_ON_STDIN=1 "$NATIVE_CLIENT" native 400 300 < "$UMBRIEL_RUNTIME_DIR/native.fifo" > "$LOG" 2>&1 &
exec {native_fd}> "$UMBRIEL_RUNTIME_DIR/native.fifo"
wait_for_windows 1
"$NATIVE_CLIENT" cover 400 300 > "$UMBRIEL_RUNTIME_DIR/cover.log" 2>&1 &
wait_for_windows 2
"$UMBRIEL" settle

repaints() { grep -c '^repainted ' "$LOG" || true; }
wait_for_repaints() {
  for _ in $(seq 400); do
    (($(repaints) >= $1)) && return 0
    sleep 0.005
  done
  echo "the background_render window got only $(repaints) of $1 frame callbacks"
  exit 1
}

printf R >&"$native_fd"
sleep 0.5 # real time: no callback may arrive within several keepalive periods
if (($(repaints) != 0)); then
  echo "the native window received a frame callback without the rule"
  exit 1
fi
# The request left pending above completes once the rule applies.
set_background_render true
wait_for_repaints 1
start=${EPOCHREALTIME/[.,]/}
for n in $(seq 2 11); do
  printf R >&"$native_fd"
  wait_for_repaints "$n"
done
elapsed_ms=$(((${EPOCHREALTIME/[.,]/} - start) / 1000))
if ((elapsed_ms >= 800)); then
  echo "ten callbacks took ${elapsed_ms} ms, no faster than the keepalive"
  exit 1
fi
echo "a native window scrolled off its output got no callbacks without the rule, and ten in ${elapsed_ms} ms with it"
