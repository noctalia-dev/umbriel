#!/usr/bin/env bash
# harness: outputs=2
# Closing a temporary scrolling-layout column restores the most recently focused member of the nearest surviving
# column. That workspace-local replacement must preserve keyboard focus and held keys on another output.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

spawn_client() {
  local title=$1
  "$CLIENT" "$title" 1200 700 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
}

windows() { "$UMBRIEL" windows --json; }

wait_for_count() {
  local want=$1
  for _ in $(seq 60); do
    [[ $(windows | jq 'length') -eq $want ]] && return 0
    sleep 0.1
  done
  echo "expected $want windows, got: $(windows)"
  return 1
}

field_of() {
  windows | jq -r --arg title "$1" --arg field "$2" '.[] | select(.title == $title) | .[$field]'
}

wait_for_active() {
  local title=$1
  for _ in $(seq 40); do
    [[ $(field_of "$title" active) == true ]] && return 0
    sleep 0.05
  done
  echo "expected '$title' to be active: $(windows)"
  return 1
}

wait_for_stack() {
  for _ in $(seq 40); do
    if windows | jq -e '
      [.[] | select(.title == "scroll-close-top")] as $top
      | [.[] | select(.title == "scroll-close-bottom")] as $bottom
      | ($top | length == 1)
        and ($bottom | length == 1)
        and ($top[0].x == $bottom[0].x)
        and ($top[0].y < $bottom[0].y)
    ' > /dev/null; then
      return 0
    fi
    sleep 0.05
  done
  echo "expected a top and bottom stack: $(windows)"
  return 1
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[layout]
mode = "scrolling"

[input.focus]
follows_mouse = "off"

[output.HEADLESS-1]
position = [0, 0]

[output.HEADLESS-2]
position = [1280, 0]

[[window_rule]]
match.title = "^scroll-close-"
default_output = "HEADLESS-1"

[[window_rule]]
match.title = "^scroll-close-game$"
default_output = "HEADLESS-2"
default_fullscreen = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn_client scroll-close-top
wait_for_count 1
spawn_client scroll-close-bottom
wait_for_count 2
"$UMBRIEL" msg window-focus-warp "$(field_of scroll-close-bottom id)" > /dev/null
"$UMBRIEL" msg window-consume-left > /dev/null
wait_for_stack

bottom_id=$(field_of scroll-close-bottom id)
"$UMBRIEL" msg window-focus "$bottom_id" > /dev/null
wait_for_active scroll-close-bottom

spawn_client scroll-close-temporary
wait_for_count 3
wait_for_active scroll-close-temporary

temporary_id=$(field_of scroll-close-temporary id)
"$UMBRIEL" msg window-close "$temporary_id" > /dev/null
for _ in $(seq 40); do
  grep -q '^unmapped$' "$UMBRIEL_RUNTIME_DIR/scroll-close-temporary.log" && break
  sleep 0.1
done
if ! grep -q '^unmapped$' "$UMBRIEL_RUNTIME_DIR/scroll-close-temporary.log"; then
  echo "temporary window did not unmap: $(< "$UMBRIEL_RUNTIME_DIR/scroll-close-temporary.log")"
  exit 1
fi
wait_for_count 2
wait_for_active scroll-close-bottom

echo "closing a temporary column restores its nearest column's most recently focused row"

readonly GAME_LOG=$UMBRIEL_RUNTIME_DIR/scroll-close-game.log
"$UMBRIEL_SEAT_LOG_CLIENT" scroll-close-game > "$GAME_LOG" 2>&1 &
await_window scroll-close-game
game_id=$(field_of scroll-close-game id)

close_while_key_held() {
  local title=$1 pid=$2 ending=$3 expected=$4 workspace pressed released tapped enters leaves remembered
  workspace=$(field_of "$title" workspace)
  "$UMBRIEL" msg window-focus "$(field_of "$title" id)" > /dev/null
  [[ $(field_of "$title" focused) == true ]] || { echo "$title did not own local focus"; exit 1; }
  "$UMBRIEL" msg window-focus-warp "$game_id" > /dev/null
  wait_for_active scroll-close-game
  "$UMBRIEL" settle
  pressed=$(events "$GAME_LOG" 'keyboard-key code=17 state=pressed')
  released=$(events "$GAME_LOG" 'keyboard-key code=17 state=released')
  tapped=$(events "$GAME_LOG" 'keyboard-key code=30 state=pressed')
  pointer_hold 2560 720 keyboard-only key-press 17 -- tap 30 mark observed hold key-release 17
  await_lines "$GAME_LOG" 'keyboard-key code=17 state=pressed' "$((pressed + 1))" 0.025
  enters=$(events "$GAME_LOG" keyboard-enter)
  leaves=$(events "$GAME_LOG" keyboard-leave)

  if [[ $ending == unmap ]]; then
    "$UMBRIEL" msg window-close "$(field_of "$title" id)" > /dev/null
    await_lines "$UMBRIEL_RUNTIME_DIR/$title.log" unmapped 1 0.025
    kill -0 "$pid" || { echo "$title exited instead of remaining unmapped"; exit 1; }
  else
    kill "$pid"
    wait "$pid" 2> /dev/null || true
  fi
  await_window_closed "$title"
  "$UMBRIEL" settle
  pointer_step observed
  await_lines "$GAME_LOG" 'keyboard-key code=30 state=pressed' "$((tapped + 1))" 0.025
  if [[ $(field_of scroll-close-game active) != true \
      || $(events "$GAME_LOG" keyboard-enter) != "$enters" \
      || $(events "$GAME_LOG" keyboard-leave) != "$leaves" ]]; then
    echo "$title ($ending): closing on another output interrupted keyboard focus: $(windows | jq -c 'map({title, output, focused, active})')"
    exit 1
  fi
  remembered=$(windows | jq -r --arg workspace "$workspace" '.[] | select(.workspace == $workspace and .focused) | .title')
  [[ $remembered == "$expected" ]] || { echo "$title: expected local replacement '$expected', got '$remembered'"; exit 1; }

  pointer_release
  await_lines "$GAME_LOG" 'keyboard-key code=17 state=released' "$((released + 1))" 0.025
}

for follows in off sloppy; do
  sed -i "s/^follows_mouse = .*/follows_mouse = \"$follows\"/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  for fullscreen in true false; do
    "$UMBRIEL" msg window-focus-warp "$game_id" > /dev/null
    if [[ $(field_of scroll-close-game fullscreen) != "$fullscreen" ]]; then
      "$UMBRIEL" msg window-toggle-fullscreen > /dev/null
    fi
    "$UMBRIEL" settle
    [[ $(field_of scroll-close-game fullscreen) == "$fullscreen" ]] || { echo "foreground fullscreen state did not become $fullscreen"; exit 1; }
    for ending in unmap disconnect; do
      title=scroll-close-$follows-$fullscreen-$ending
      anchor=$title-anchor
      spawn_client "$anchor"
      await_window "$anchor"
      "$CLIENT" "$title" 1200 700 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
      closing_pid=$!
      await_window "$title"
      close_while_key_held "$title" "$closing_pid" "$ending" "$anchor"
    done
  done
done

# Closing the last window on the other output's active workspace also preserves input delivery.
"$UMBRIEL" msg workspace-switch --index 2 --output HEADLESS-1 > /dev/null
title=scroll-close-last
"$CLIENT" "$title" 1200 700 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
closing_pid=$!
await_window "$title"
close_while_key_held "$title" "$closing_pid" unmap ''

echo 'background unmaps and disconnects preserved keyboard ownership, held-key release, new key delivery, and local focus memory'
