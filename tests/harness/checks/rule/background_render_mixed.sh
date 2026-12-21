#!/usr/bin/env bash
# harness: outputs=2
# Two hidden clients on different refresh rates keep their own cadence, and frequent suspension syncs do not starve them.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'
[animation]
enabled = false
[output.HEADLESS-1]
mode = "1280x720@5"
[output.HEADLESS-2]
mode = "1280x720@60"
[[window_rule]]
match.title = "^slow$"
default_output = "HEADLESS-1"
background_render = true
[[window_rule]]
match.title = "^fast$"
default_output = "HEADLESS-2"
background_render = true
[[window_rule]]
match.title = "^churn$"
default_output = "HEADLESS-2"
EOF
"$UMBRIEL" msg config-reload > /dev/null

declare -A PIDS=()
for name in slow fast; do
  mkfifo "$UMBRIEL_RUNTIME_DIR/$name.fifo"
  exec {fd}<> "$UMBRIEL_RUNTIME_DIR/$name.fifo"
  REPAINT_ON_STDIN=1 LOG_SUSPENDED=1 "$UMBRIEL_UNMAP_CLIENT" "$name" 400 300 <&"$fd" \
    > "$UMBRIEL_RUNTIME_DIR/$name.log" 2>&1 &
  PIDS[$name]=$!
  await_window "$name"
done
for output in HEADLESS-1 HEADLESS-2; do
  "$UMBRIEL" msg workspace-switch --index 2 --output "$output" > /dev/null
done
"$UMBRIEL" settle
"$UMBRIEL" windows --json | jq -e 'length == 2 and all(.[]; .visible | not)
  and any(.[]; .title == "slow" and .output == "HEADLESS-1")
  and any(.[]; .title == "fast" and .output == "HEADLESS-2")' > /dev/null

# The first request can just catch a tick. Four callbacks still span at least three periods (600 ms at 5 Hz).
measure() {
  local name=$1 start=${EPOCHREALTIME/[.,]/}
  for count in 1 2 3 4; do
    printf R > "$UMBRIEL_RUNTIME_DIR/$name.fifo"
    await_lines "$UMBRIEL_RUNTIME_DIR/$name.log" 'repainted ' "$count" 0.01 >&2 || return 1
  done
  echo $(((${EPOCHREALTIME/[.,]/} - start) / 1000))
}
slow=$(measure slow)
fast=$(measure fast)
((slow >= 590 && fast < 590))

# Repeated suspension syncs faster than the 5 Hz interval must not reset slow's deadline and starve it.
kill "${PIDS[fast]}"
wait "${PIDS[fast]}" 2> /dev/null || true
"$UMBRIEL_UNMAP_CLIENT" churn 400 300 > "$UMBRIEL_RUNTIME_DIR/churn.log" 2>&1 &
await_window churn
ws=2
for target in 5 6; do
  printf R > "$UMBRIEL_RUNTIME_DIR/slow.fifo"
  reached=0
  for _ in $(seq 30); do
    if (($(events "$UMBRIEL_RUNTIME_DIR/slow.log" 'repainted ') >= target)); then
      reached=1
      break
    fi
    ws=$((ws == 1 ? 2 : 1))
    "$UMBRIEL" msg workspace-switch --index "$ws" --output HEADLESS-2 > /dev/null
    sleep 0.05
  done
  if ((reached == 0)); then
    echo "frequent suspension syncs starved slow before repaint $target: $(< "$UMBRIEL_RUNTIME_DIR/slow.log")"
    exit 1
  fi
done
echo "four hidden callbacks took ${slow} ms at 5 Hz and ${fast} ms at 60 Hz, and suspension syncs did not starve 5 Hz"
