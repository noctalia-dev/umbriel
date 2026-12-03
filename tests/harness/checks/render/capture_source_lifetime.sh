#!/usr/bin/env bash
# Abandoned private sources must not exhaust the scene-output slots, while a
# paused client can still reuse a source resource it retains.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" capture-lifetime 80 80 > "$UMBRIEL_RUNTIME_DIR/window.log" 2>&1 &
await_window capture-lifetime
id=$(window_by_title capture-lifetime | jq -r .id)
fds=()
pids=()
for n in $(seq 1 65); do
  fifo="$UMBRIEL_RUNTIME_DIR/control-$n"
  log="$UMBRIEL_RUNTIME_DIR/capture-$n.log"
  mkfifo "$fifo"
  CAPTURE_CONTROL=1 CAPTURE_PROBES='10 10 20 20' "$UMBRIEL_CAPTURE_CLIENT" --window "$id" --capture-scale 0.5 \
    < "$fifo" > "$log" 2>&1 &
  pids+=("$!")
  exec {fd}>"$fifo"
  fds+=("$fd")
  await_lines "$log" 'frame ' 1 0.01
  if ((n == 1)); then
    await_lines "$log" "probe window:$id .*x=10 y=10 rgb=00ff00" 1 0.01
    await_lines "$log" "probe window:$id .*x=20 y=20 rgb=00ff00" 1 0.01
    printf 'scale 0.25\n' >&"$fd"
    await_lines "$log" 'scale-set' 1 0.01
    await_lines "$log" "probe window:$id .*x=10 y=10 rgb=00ff00" 2 0.01
    printf 'pause\n' >&"$fd"
    await_lines "$log" 'capture-paused' 1 0.01
  else
    printf 'release\n' >&"$fd"
    await_lines "$log" 'capture-released' 1 0.01
  fi
  if ((n == 2)); then
    printf 'resume\n' >&"${fds[0]}"
    await_lines "$UMBRIEL_RUNTIME_DIR/capture-1.log" 'frame ' 3 0.01
    printf 'release\n' >&"${fds[0]}"
    await_lines "$UMBRIEL_RUNTIME_DIR/capture-1.log" 'capture-released' 1 0.01
  fi
done

"$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/native.log" 2>&1 &
native_pid=$!
await_lines "$UMBRIEL_RUNTIME_DIR/native.log" 'frame ' 1 0.01
for pid in "${pids[@]}"; do
  kill -0 "$pid"
  kill "$pid"
  wait "$pid" || true
done
kill "$native_pid"
wait "$native_pid" || true

check_reserved_native_slot() {
  local order=$1 window_pid id pid fd first_fd
  local -a private_pids=()
  FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" "capture-capacity-$order" 80 80 \
    > "$UMBRIEL_RUNTIME_DIR/window-$order.log" 2>&1 &
  window_pid=$!
  await_window "capture-capacity-$order"
  id=$(window_by_title "capture-capacity-$order" | jq -r .id)
  if [[ $order == native-first ]]; then
    "$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/native-$order.log" 2>&1 &
    native_pid=$!
    await_lines "$UMBRIEL_RUNTIME_DIR/native-$order.log" 'frame ' 1 0.01
  fi
  mkfifo "$UMBRIEL_RUNTIME_DIR/$order-first.fifo"
  for n in $(seq 1 63); do
    if ((n == 1)); then
      CAPTURE_CONTROL=1 "$UMBRIEL_CAPTURE_CLIENT" --window "$id" --capture-scale 0.5 \
        < "$UMBRIEL_RUNTIME_DIR/$order-first.fifo" > "$UMBRIEL_RUNTIME_DIR/$order-private-1.log" 2>&1 &
      exec {first_fd}>"$UMBRIEL_RUNTIME_DIR/$order-first.fifo"
    else
      "$UMBRIEL_CAPTURE_CLIENT" --window "$id" --capture-scale 0.5 \
        > "$UMBRIEL_RUNTIME_DIR/$order-private-$n.log" 2>&1 &
    fi
    private_pids+=("$!")
    await_lines "$UMBRIEL_RUNTIME_DIR/$order-private-$n.log" 'frame ' 1 0.01
  done
  mkfifo "$UMBRIEL_RUNTIME_DIR/$order-extra.fifo"
  CAPTURE_CONTROL=1 "$UMBRIEL_CAPTURE_CLIENT" --window "$id" --capture-scale 0.5 \
    < "$UMBRIEL_RUNTIME_DIR/$order-extra.fifo" > "$UMBRIEL_RUNTIME_DIR/$order-extra.log" 2>&1 &
  pid=$!
  exec {fd}>"$UMBRIEL_RUNTIME_DIR/$order-extra.fifo"
  await_lines "$UMBRIEL_RUNTIME_DIR/$order-extra.log" 'session-stopped ' 1 0.01
  if grep -q '^frame ' "$UMBRIEL_RUNTIME_DIR/$order-extra.log"; then
    echo "$order: an extra private source unexpectedly received a frame"
    exit 1
  fi
  if [[ $order == private-first ]]; then
    "$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/native-$order.log" 2>&1 &
    native_pid=$!
    await_lines "$UMBRIEL_RUNTIME_DIR/native-$order.log" 'frame ' 1 0.01
  fi
  printf 'release\n' >&"$first_fd"
  await_lines "$UMBRIEL_RUNTIME_DIR/$order-private-1.log" 'capture-released' 1 0.01
  printf 'release\nresume\n' >&"$fd"
  await_lines "$UMBRIEL_RUNTIME_DIR/$order-extra.log" 'frame ' 1 0.01
  kill "$pid" "$native_pid"
  exec {fd}>&- {first_fd}>&-
  wait "$pid" "$native_pid" || true
  for pid in "${private_pids[@]}"; do
    kill "$pid"
    wait "$pid" || true
  done
  kill "$window_pid"
  wait "$window_pid" || true
}

check_reserved_native_slot private-first
check_reserved_native_slot native-first
echo 'unused sources are reclaimed and native capture remains available at the private source limit'
