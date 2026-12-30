#!/usr/bin/env bash
# Actions that come in pairs or directions each reach their own transition between workspaces and outputs, and the
# cursor hides and shows. Five outputs form a cross, so the four directions and both ends of the cycle all lead
# somewhere else.
set -euo pipefail

source "$UMBRIEL_REPO/tests/harness/action_pairs_lib.sh"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[input.cursor]
follows_focus = true
CONFIG
for output in \
  "HEADLESS-1|1280, 720|\"one\", \"two\", \"three\"" \
  "west|0, 720|\"w\"" "east|2560, 720|\"e\"" "north|1280, 0|\"n\"" "south|1280, 1440|\"s\""; do
  IFS='|' read -r name position names <<< "$output"
  printf '\n[output.%s]\nmode = "1280x720"\nposition = [%s]\nworkspaces = [%s]\n' "$name" "$position" "$names" \
    >> "$UMBRIEL_CONFIG"
done
"$UMBRIEL" msg config-reload > /dev/null
for name in west east north south; do
  "$UMBRIEL" output-create "$name" > /dev/null
done

workspaces() { "$UMBRIEL" workspaces --json | jq -r "$@"; }
focused_output() { workspaces '.[] | select(.focused) | .output'; }
focused_workspace() { workspaces '.[] | select(.focused) | .name'; }
workspace_order() { workspaces '[.[] | select(.output == "HEADLESS-1")] | sort_by(.index) | map(.name) | join(" ")'; }
output_of_two() { workspaces '.[] | select(.name == "two") | .output'; }
output_of_b() { windows '.[] | select(.title == "b") | .output'; }
workspace_of_b() {
  workspaces --arg id "$(windows '.[] | select(.title == "b") | .workspace')" '.[] | select(.id == $id) | .name'
}
# Where b is and which workspace shows, to tell a silent move from one that follows.
b_and_focus() { echo "$(workspace_of_b) $(focused_workspace)"; }

run output-focus-next
run workspace-switch two
spawn b
expect focused_output HEADLESS-1 "start"
expect b_and_focus "two two" "start"

# Workspaces of one output.
reaches focused_workspace workspace-next three run workspace-switch two
reaches focused_workspace workspace-previous one run workspace-switch two
reaches focused_workspace window-focus-or-workspace-down three run workspace-switch two
reaches focused_workspace window-focus-or-workspace-up one run workspace-switch two
for action in window-move-to-workspace column-move-to-workspace; do
  reaches b_and_focus "$action-next" "three three" run window-move-to-workspace two
  reaches b_and_focus "$action-previous" "one one" run window-move-to-workspace two
done
reaches b_and_focus window-move-or-workspace-down "three three" run window-move-to-workspace two
reaches b_and_focus window-move-or-workspace-up "one one" run window-move-to-workspace two
fetch() {
  focus b
  run window-move-to-workspace two
}
reaches b_and_focus window-move-to-workspace-silent-next "three two" fetch
reaches b_and_focus window-move-to-workspace-silent-previous "one two" fetch
reaches workspace_order workspace-move-down "one three two" run workspace-move-up
reaches workspace_order workspace-move-up "two one three" run workspace-move-down

# Outputs. The cycle runs left to right, then top to bottom: west, north, HEADLESS-1, south, east.
bring_window() { run window-move-to-workspace two; }
bring_workspace() { run workspace-move-to-output HEADLESS-1; }
bring_windows() { run workspace-swap two; }
for step in "left west" "right east" "up north" "down south" "next south" "previous north"; do
  read -r way output <<< "$step"
  reaches focused_output "output-focus-$way" "$output" focus b
  reaches output_of_b "window-move-to-output-$way" "$output" bring_window
  reaches output_of_two "workspace-move-to-output-$way" "$output" bring_workspace
  reaches output_of_b "workspace-swap-active-output-$way" "$output" bring_windows
  [[ $way == next || $way == previous ]] && continue
  reaches output_of_b "column-move-to-output-$way" "$output" bring_window
  reaches focused_output "window-focus-or-output-$way" "$output" focus b
  reaches output_of_b "window-move-or-output-$way" "$output" bring_window
done

# Power and desktop membership of one output.
powered() { "$UMBRIEL" outputs --json | jq -r '.[] | select(.name == "east") | "\(.enabled) \(.powered)"'; }
expect powered "true true" "start"
run dpms-off east
expect powered "true false" "dpms-off"
run dpms-on east
expect powered "true true" "dpms-on"
run output-disable east
expect powered "false false" "output-disable"
run output-enable east
expect powered "true true" "output-enable"

# The cursor over an empty output.
run output-focus-left
cursor_drawn() { "$UMBRIEL" cursor-state --json | jq '.image != null'; }
expect cursor_drawn true "start"
run cursor-hide
expect cursor_drawn false "cursor-hide"
run cursor-show
expect cursor_drawn true "cursor-show"

echo "every paired workspace and output action reached its own transition"
