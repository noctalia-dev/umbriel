#!/usr/bin/env bash
# A cancelled drag must retire its finger stream even across overview teardown or removal of the source.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false

[colors]
insert_hint = "#FF0000FF"

[appearance]
drag_opacity = 0.0

[overview]
background_blur = false
shortcuts = false
zoom = 0.5
scroll_factor_vertical = 1.0

[output.HEADLESS-1]
position = [0, 0]
workspaces = 2

[output.HEADLESS-2]
position = [1280, 0]
workspaces = 2
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

hint_pixels() {
  grim "$UMBRIEL_RUNTIME_DIR/hint.png"
  "$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/hint.png" count 'r > 0.7 && g < 0.2 && b < 0.2'
}

active_row() {
  "$UMBRIEL" workspaces --json | jq -er '.[] | select(.active) | .index'
}

FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" cancelled-card > /dev/null 2>&1 &
await_window cancelled-card
"$UMBRIEL" settle
source_id=$(window_by_title cancelled-card | jq -er .id)
workspace=$(window_by_title cancelled-card | jq -er .workspace)
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle

for cause in escape lock unmap unplug; do
  width=1280
  if [[ $cause == unplug ]]; then
    FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" cancelled-card > /dev/null 2>&1 &
    await_window cancelled-card
    "$UMBRIEL" output-create HEADLESS-2 > /dev/null
    "$UMBRIEL" settle
    width=2560
  fi
  # At half zoom, 400 units bring row 2 under this stationary pointer. Keep the
  # finger down across cancellation and send an identical gesture after its stop.
  read -r x y < <(window_by_title cancelled-card | jq -r '"\(320 + (.x + .w/2)/2 | round) \(180 + (.y + .h/2)/2 | round)"')
  pointer_hold "$width" 720 move "$x" "$y" press 272 move "$((x + 30))" "$y" \
    -- axis vertical 400 mark panned hold release 272 mark released hold axis vertical 400 axis-stop vertical mark tail hold \
    axis vertical 400 axis-stop vertical
  if [[ $cause == escape ]]; then
    # A second device vanishing mid-stream must restore its pan and preserve the card.
    "$UMBRIEL" settle
    grim "$UMBRIEL_RUNTIME_DIR/lift.png"
    coproc pad { "$UMBRIEL_POINTER_CLIENT" 1280 720 axis vertical 400 mark moving hold; }
    read -r -t 10 mark <&"${pad[0]}"
    [[ $mark == moving ]]
    "$UMBRIEL" settle
    grim "$UMBRIEL_RUNTIME_DIR/moving.png"
    read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/lift.png" diff "$UMBRIEL_RUNTIME_DIR/moving.png")
    (( changed > 100 )) || { echo "the second device never panned the preview"; exit 1; }
    pid=$pad_PID
    echo >&"${pad[1]}"
    wait "$pid"
    "$UMBRIEL" settle
    grim "$UMBRIEL_RUNTIME_DIR/reset.png"
    read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/lift.png" diff "$UMBRIEL_RUNTIME_DIR/reset.png")
    (( changed == 0 )) || { echo "losing the touchpad left a displaced preview"; exit 1; }
  fi
  pointer_step panned
  "$UMBRIEL" settle
  (( $(hint_pixels) > 100 )) || { echo "$cause: no visible insertion hint during drag"; exit 1; }

  case $cause in
    escape)
      "$UMBRIEL_POINTER_CLIENT" 1280 720 keyboard-only tap 1
      ;;
    lock)
      mkfifo "$UMBRIEL_RUNTIME_DIR/lock.fifo"
      exec {lock_fd}<>"$UMBRIEL_RUNTIME_DIR/lock.fifo"
      "$UMBRIEL_LOCK_CLIENT" <&"$lock_fd" > "$UMBRIEL_RUNTIME_DIR/lock.log" 2>&1 &
      await_lines "$UMBRIEL_RUNTIME_DIR/lock.log" locked 1
      echo unlock >&"$lock_fd"
      await_lines "$UMBRIEL_RUNTIME_DIR/lock.log" unlocked 1
      ;;
    unmap)
      "$UMBRIEL" msg window-close "$source_id" > /dev/null
      await_window_closed cancelled-card
      ;;
    unplug)
      "$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
      ;;
  esac
  pointer_step released
  "$UMBRIEL" settle
  if [[ $cause == unplug ]]; then
    [[ $(window_by_title cancelled-card | jq -er .output) == HEADLESS-2 ]] || { echo "lost evacuated card"; exit 1; }
    "$UMBRIEL" msg overview-open > /dev/null
    "$UMBRIEL_POINTER_CLIENT" 1280 720 move 640 360
    "$UMBRIEL" settle
  elif [[ $cause != unmap ]]; then
    [[ $(window_by_title cancelled-card | jq -er .workspace) == "$workspace" ]] || {
      echo "$cause committed the cancelled drop"
      exit 1
    }
    "$UMBRIEL" msg overview-open > /dev/null
    "$UMBRIEL" settle
  fi
  [[ $(hint_pixels) == 0 ]] || { echo "$cause left a stale hint"; exit 1; }
  [[ $(active_row) == 1 ]] || { echo "$cause selected the previewed row"; exit 1; }

  pointer_step tail
  "$UMBRIEL" settle
  [[ $(active_row) == 1 ]] || { echo "$cause let the trailing finger input select another row"; exit 1; }
  grim "$UMBRIEL_RUNTIME_DIR/tail.png"
  read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/hint.png" diff "$UMBRIEL_RUNTIME_DIR/tail.png")
  (( changed == 0 )) || { echo "$cause: late events moved the preview"; exit 1; }
  pointer_release
  "$UMBRIEL" settle
  [[ $(active_row) == 2 ]] || { echo "$cause swallowed a fresh gesture"; exit 1; }
  [[ $cause == unplug ]] && break
  "$UMBRIEL" msg workspace-switch --index 1 > /dev/null
  "$UMBRIEL" settle
done
