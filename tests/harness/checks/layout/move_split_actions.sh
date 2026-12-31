#!/usr/bin/env bash
# A signed step moves the same shared divider from either side, not the focused tile's outer edge.
set -euo pipefail

act() { "$UMBRIEL" msg "$@" > /dev/null; }
windows() { "$UMBRIEL" windows --json; }

wait_count() {
  for _ in $(seq 60); do
    [[ $(windows | jq 'length') == "$1" ]] && return
    sleep 0.1
  done
  echo "expected $1 window(s): $(windows)"
  return 1
}

focus() {
  act window-focus "$1"
  "$UMBRIEL" settle
}

# Sample both sides of the divider and both outer edges, accounting for the configured gap.
axis_edges() {
  local axis=$1 extent=w
  [[ $axis != y ]] || extent=h
  windows | jq -r --arg axis "$axis" --arg extent "$extent" --arg first "$2" --arg last "$3" '
    (first(.[] | select(.id == $first))) as $a | (first(.[] | select(.id == $last))) as $b
    | "\($a[$axis]) \($a[$axis] + $a[$extent]) \($b[$axis]) \($b[$axis] + $b[$extent])"'
}

# The step is in pixels of the 1280x720 output; the action takes it as a fraction.
check_step() {
  local axis=$1 first=$2 last=$3 dx dy step=$(( $4 + $5 ))
  dx=$(jq -n "$4 / 1280")
  dy=$(jq -n "$5 / 720")
  shift 5
  local outer_start a b outer_end new_start new_a new_b new_end
  read -r outer_start a b outer_end < <(axis_edges "$axis" "$first" "$last")
  if (($#)); then
    "$@"
  else
    act window-move-split "$dx" "$dy"
  fi
  "$UMBRIEL" settle
  read -r new_start new_a new_b new_end < <(axis_edges "$axis" "$first" "$last")
  if ((new_start != outer_start || new_end != outer_end || new_a - a != step || new_b - b != step)); then
    echo "expected divider $axis to move $step pixels with its outer edges fixed: $outer_start $a $b $outer_end -> $new_start $new_a $new_b $new_end"
    return 1
  fi
}

check_pair() {
  local axis=$1 first=$2 last=$3
  local dx=-20 dy=0
  if [[ $axis == y ]]; then
    dx=0
    dy=-20
  fi
  local id
  for id in "$first" "$last"; do
    focus "$id"
    check_step "$axis" "$first" "$last" "$dx" "$dy"
    check_step "$axis" "$first" "$last" "$((-dx))" "$((-dy))"
  done
}

ordered_ids() {
  windows | jq -r --arg axis "$1" 'sort_by(.[$axis]) | .[].id'
}

geometry() {
  windows | jq -c 'sort_by(.id) | map({x,y,w,h})'
}

for mode in scrolling dwindle master vertical; do
  layout=$mode
  workspace_axis=vertical
  axis=x
  if [[ $mode == vertical ]]; then
    layout=scrolling
    workspace_axis=horizontal
    axis=y
  fi
  cat > "$UMBRIEL_CONFIG" <<EOF
[general]
xwayland = false
show_cheatsheet = false
autostart = []

[animation]
enabled = false

[layout]
mode = "$layout"

[layout.scrolling]
default_extent_fraction = 0.3

[output.HEADLESS-1]
workspace_axis = "$workspace_axis"

[keybinds]
"Mod+H" = "window-move-split -0.015625 0"
EOF
  act config-reload

  foot --title=first sh -c 'sleep 120' > /dev/null 2>&1 &
  pid_a=$!
  wait_count 1
  "$UMBRIEL" settle
  before=$(geometry)
  act window-move-split -0.02 0.02
  "$UMBRIEL" settle
  [[ $(geometry) == "$before" ]] || { echo "$mode: single tile resized"; exit 1; }

  foot --title=second sh -c 'sleep 120' > /dev/null 2>&1 &
  pid_b=$!
  wait_count 2
  "$UMBRIEL" settle
  mapfile -t ids < <(ordered_ids "$axis")
  echo "checking $mode $axis divider"
  check_pair "$axis" "${ids[@]}"

  if [[ $mode == scrolling ]]; then
    check_step x "${ids[0]}" "${ids[1]}" -20 0 \
      "$UMBRIEL_POINTER_CLIENT" 1280 720 mod logo tap 35 mod none
    foot --title=third sh -c 'sleep 120' > /dev/null 2>&1 &
    pid_c=$!
    wait_count 3
    "$UMBRIEL" settle
    mapfile -t three < <(ordered_ids x)
    focus "${three[1]}"
    check_step x "${three[0]}" "${three[1]}" -20 0
    check_step x "${three[1]}" "${three[2]}" 20 0
    kill "$pid_c"
    wait_count 2
    "$UMBRIEL" settle

    focus "${ids[1]}"
    act window-move-split -0.9 0
    "$UMBRIEL" settle
    at_limit=$(geometry)
    act window-move-split -0.02 0
    "$UMBRIEL" settle
    [[ $(geometry) == "$at_limit" ]] || { echo "scrolling divider moved past its limit"; exit 1; }
    check_step x "${ids[0]}" "${ids[1]}" 20 0
    check_step x "${ids[0]}" "${ids[1]}" 20 0

    act window-toggle-fullscreen
    "$UMBRIEL" settle
    before=$(geometry)
    act window-move-split 0.02 -0.02
    "$UMBRIEL" settle
    [[ $(geometry) == "$before" ]] || { echo "fullscreen resize was not ignored"; exit 1; }
    act window-toggle-fullscreen
    act window-consume-left
    "$UMBRIEL" settle
    mapfile -t ids < <(ordered_ids y)
    check_pair y "${ids[@]}"

    act window-toggle-floating
    "$UMBRIEL" settle
    before=$(geometry)
    act window-move-split 0.02 -0.02
    "$UMBRIEL" settle
    [[ $(geometry) == "$before" ]] || { echo "floating resize was not ignored"; exit 1; }
  elif [[ $mode == master ]]; then
    foot --title=third sh -c 'sleep 120' > /dev/null 2>&1 &
    pid_c=$!
    wait_count 3
    "$UMBRIEL" settle
    mapfile -t stack < <(windows | jq -r 'group_by(.x) | last | sort_by(.y) | .[].id')
    check_pair y "${stack[@]}"
    kill "$pid_c"
  fi
  kill "$pid_a" "$pid_b" 2>/dev/null || true
  wait_count 0
done
