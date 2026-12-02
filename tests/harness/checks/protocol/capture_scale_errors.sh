#!/usr/bin/env bash
# Invalid requests are rejected without affecting other clients.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" capture-scale-errors 80 80 > "$UMBRIEL_RUNTIME_DIR/window.log" 2>&1 &
await_window capture-scale-errors
id=$(window_by_title capture-scale-errors | jq -r .id)
mkfifo "$UMBRIEL_RUNTIME_DIR/survivor.fifo"
CAPTURE_CONTROL=1 "$UMBRIEL_CAPTURE_CLIENT" --window "$id" --capture-scale 0.25 \
  < "$UMBRIEL_RUNTIME_DIR/survivor.fifo" > "$UMBRIEL_RUNTIME_DIR/survivor.log" 2>&1 &
survivor_pid=$!
exec {survivor_fd}>"$UMBRIEL_RUNTIME_DIR/survivor.fifo"
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'frame ' 1

check_error() {
  local name=$1 mode=$2 command=$3 interface=$4 code=$5
  local fifo="$UMBRIEL_RUNTIME_DIR/$name.fifo" log="$UMBRIEL_RUNTIME_DIR/$name.log" pid fd
  local -a args=(--window "$id")
  local -a environment=(CAPTURE_CONTROL=1)
  if [[ $mode == private || $mode == recreate || $mode == closed ]]; then
    args+=(--capture-scale 0.5)
  fi
  if [[ $mode == deferred ]]; then environment+=(CAPTURE_DEFER_START=1); fi
  if [[ $mode == closed ]]; then environment+=(CAPTURE_KEEP_CLOSED_SCALE=1); fi
  mkfifo "$fifo"
  env "${environment[@]}" "$UMBRIEL_CAPTURE_CLIENT" "${args[@]}" < "$fifo" > "$log" 2>&1 &
  pid=$!
  exec {fd}>"$fifo"
  if [[ $mode == deferred ]]; then
    await_lines "$log" 'protocol-test-ready' 1
  else
    await_lines "$log" 'frame ' 1
  fi
  if [[ $mode == recreate ]]; then
    printf 'destroy-scale\n' >&"$fd"
    await_lines "$log" 'scale-destroyed' 1
  elif [[ $mode == released ]]; then
    printf 'release\n' >&"$fd"
    await_lines "$log" 'capture-released' 1
  elif [[ $mode == closed ]]; then
    kill "$closed_window_pid"
    wait "$closed_window_pid" || true
    await_lines "$log" 'scale-closed ' 1
  fi
  printf 'protocol-test %s\n' "$command" >&"$fd"
  if [[ $interface == client ]]; then
    await_lines "$log" "marshal-error $code" 1
  else
    await_lines "$log" "protocol-error $interface $code" 1
  fi
  if wait "$pid"; then
    echo "$name: client unexpectedly succeeded"
    exit 1
  fi
  exec {fd}>&-
}

manager=umbriel_capture_scale_manager_v1
controller=umbriel_capture_scale_v1
check_error wrong-object private wrong-object wl_display 1
check_error missing-object private missing-object client invalid-argument
check_error initial-negative deferred initial-negative "$manager" 2
check_error initial-over deferred initial-over "$manager" 2
check_error scale-negative private scale-negative "$controller" 0
check_error scale-over private scale-over "$controller" 0
check_error late native create "$manager" 1
check_error late-after-release released create "$manager" 1
check_error duplicate private create "$manager" 1
check_error recreate recreate create "$manager" 1

printf 'scale 0.5\nsync survivor\n' >&"$survivor_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'scale-set' 1
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'frame ' 2
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'synced survivor ' 1
kill "$survivor_pid"
exec {survivor_fd}>&-
wait "$survivor_pid" || true
"$UMBRIEL_CAPTURE_CLIENT" --window "$id" --capture-scale 0.5 > "$UMBRIEL_RUNTIME_DIR/after-errors.log" 2>&1 &
pid=$!
await_lines "$UMBRIEL_RUNTIME_DIR/after-errors.log" 'frame ' 1
kill "$pid"
wait "$pid" || true
FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" capture-scale-closed 80 80 \
  > "$UMBRIEL_RUNTIME_DIR/closed-window.log" 2>&1 &
closed_window_pid=$!
await_window capture-scale-closed
id=$(window_by_title capture-scale-closed | jq -r .id)
check_error closed closed scale-after-close "$controller" 2
FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" capture-scale-inert 80 80 \
  > "$UMBRIEL_RUNTIME_DIR/inert-window.log" 2>&1 &
closed_window_pid=$!
await_window capture-scale-inert
id=$(window_by_title capture-scale-inert | jq -r .id)
check_error inert-handle closed create "$manager" 0
echo 'invalid capture-scale requests report their protocol errors without affecting other clients'
