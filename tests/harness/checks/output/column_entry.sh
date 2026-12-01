#!/usr/bin/env bash
# harness: outputs=2
# Directional column transfers enter the destination strip at the end facing the source output.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[layout.scrolling]
default_extent_fraction = 0.2
[output.HEADLESS-1]
position = [0, 0]
workspace_axis = "vertical"
workspaces = ["LEFT"]
[output.HEADLESS-2]
position = [1280, 0]
workspace_axis = "vertical"
workspaces = ["RIGHT", "EMPTY"]
[[window_rule]]
match.title = "^entry-source-"
default_output = "HEADLESS-1"
default_workspace = "LEFT"
[[window_rule]]
match.title = "^entry-left-"
default_output = "HEADLESS-1"
default_workspace = "LEFT"
[[window_rule]]
match.title = "^entry-right-"
default_output = "HEADLESS-2"
default_workspace = "RIGHT"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

action() { "$UMBRIEL" msg "$@" > /dev/null; }
field() { "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg field "$2" '.[] | select(.title == $title) | .[$field]'; }
focus() { action window-focus-warp "$(field "$1" id)"; }

for member in top bottom; do
  RESIZE_FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" "entry-source-$member" > "$UMBRIEL_RUNTIME_DIR/source-$member.log" 2>&1 &
  await_window "entry-source-$member"
done
focus entry-source-bottom
action window-consume-left
action column-set-display tabbed
action window-set-primary-extent 0.25

# Three residents on either side distinguish the entry edge from insertion after remembered focus.
for side in left right; do
  for index in 1 2 3; do
    RESIZE_FILL_COLOR=0xFF3355CC "$UMBRIEL_UNMAP_CLIENT" "entry-$side-$index" > "$UMBRIEL_RUNTIME_DIR/$side-$index.log" 2>&1 &
    await_window "entry-$side-$index"
  done
done

expect_column() {
  local output=$1 column=$2 windows
  "$UMBRIEL" settle
  windows=$("$UMBRIEL" windows --json)
  if ! jq -e --arg output "$output" --argjson column "$column" '
    [.[] | select(.title == "entry-source-top")][0] as $top |
    [.[] | select(.title == "entry-source-bottom")][0] as $bottom |
    $top.output == $output and $bottom.output == $output
      and $top.column == $column and $bottom.column == $column
      and $top.tabbed and $bottom.tabbed and $top.tab_hidden and ($bottom.tab_hidden | not)
      and $top.tab_index == 0 and $bottom.tab_index == 1 and $bottom.active
  ' <<< "$windows" > /dev/null; then
    echo "expected the selected column at $output column $column: $(jq -c '[.[] | {title, output, column, active, tab_index, tab_hidden}]' <<< "$windows")"
    exit 1
  fi
}

for orientation in horizontal vertical; do
  if [[ $orientation == horizontal ]]; then
    forward=right
    backward=left
    axis=vertical
    position='[1280, 0]'
  else
    forward=down
    backward=up
    axis=horizontal
    position='[0, 720]'
  fi
  sed -i "s/^workspace_axis = .*/workspace_axis = \"$axis\"/" "$UMBRIEL_CONFIG"
  sed -i "/^\[output.HEADLESS-2\]/,/^\[/{s/^position = .*/position = $position/;}" "$UMBRIEL_CONFIG"
  action config-reload
  action workspace-switch RIGHT --output HEADLESS-2
  focus entry-right-2
  focus entry-source-bottom
  action column-move-to-first

  # The composite action traverses the source strip before crossing its boundary as one column.
  for index in 1 2 3; do
    action "window-move-or-output-$forward"
    expect_column HEADLESS-1 "$index"
  done
  action "window-move-or-output-$forward"
  expect_column HEADLESS-2 0

  focus entry-left-2
  focus entry-source-bottom
  action "window-move-or-output-$backward"
  expect_column HEADLESS-1 3

  action "column-move-to-output-$forward"
  expect_column HEADLESS-2 0
  action "column-move-to-output-$backward"
  expect_column HEADLESS-1 3

  # A workspace selector retains insertion after remembered focus.
  focus entry-right-1
  focus entry-source-bottom
  action column-move-to-workspace RIGHT --output HEADLESS-2
  expect_column HEADLESS-2 1

  # Empty destinations accept either entry end as their first column.
  action column-move-to-workspace LEFT --output HEADLESS-1
  action workspace-switch EMPTY --output HEADLESS-2
  focus entry-source-bottom
  action "column-move-to-output-$forward"
  expect_column HEADLESS-2 0
  action "column-move-to-output-$backward"
  expect_column HEADLESS-1 3
done

echo 'horizontal and vertical output transfers entered through the facing strip end and kept the selected tab'
