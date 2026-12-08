#!/usr/bin/env bash
# harness: outputs=2
# Pulling a workspace between a dynamic and a global output, and between two global outputs, moves only that
# workspace: the pulling output keeps its own, and the source shows the workspace it showed before. Every window is on
# screen exactly when its workspace is active on its output, anonymous labels keep their positions, and no name is
# duplicated. Each window fills with its own colour, so the screenshots prove what is on screen.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
capture_config
readonly BASE=$(< "$UMBRIEL_CONFIG")

declare -A COLOUR=(
  [ws1]='r>0.9&&g<0.1&&b<0.1'
  [ws2]='g>0.9&&r<0.1&&b<0.1'
  [music]='b>0.9&&r<0.1&&g<0.1'
  [one]='r>0.9&&g>0.9&&b<0.1'
  [two]='r>0.9&&b>0.9&&g<0.1'
)
declare -A FILL=([ws1]=0xFFFF0000 [ws2]=0xFF00FF00 [music]=0xFF0000FF [one]=0xFFFFFF00 [two]=0xFFFF00FF)

configure() {
  printf '%s\n%s\n' "$BASE" "$1" > "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
}

spawn() {
  FILL_COLOR=${FILL[$1]} "$UMBRIEL_UNMAP_CLIENT" "$1" 400 300 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
  "$UMBRIEL" settle > /dev/null
}

pointer_on() {
  local x=640
  [[ $1 == HEADLESS-2 ]] && x=1920
  "$UMBRIEL_POINTER_CLIENT" 2560 720 move "$x" 360 > /dev/null
  "$UMBRIEL" settle > /dev/null
}

# Every window is on screen exactly when its workspace is active on its output, and names are unique.
expect_consistent() {
  "$UMBRIEL" settle > /dev/null
  local workspaces windows out title workspace output active count
  workspaces=$("$UMBRIEL" workspaces --json)
  windows=$("$UMBRIEL" windows --json)
  for out in HEADLESS-1 HEADLESS-2; do
    grim -o "$out" "$UMBRIEL_RUNTIME_DIR/$out.png"
  done
  if ! jq -e '[.[] | select(.named) | .name] | length == (unique | length)' <<< "$workspaces" > /dev/null; then
    echo "$1: duplicate workspace names: $workspaces"
    exit 1
  fi
  while read -r title workspace output; do
    active=$(jq -r --arg id "$workspace" '.[] | select(.id == $id) | .active' <<< "$workspaces")
    count=$("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/$output.png" count "${COLOUR[$title]}")
    if [[ $active == true ]] && (( count < 1000 )); then
      echo "$1: $title is on the active workspace of $output but not on screen ($count px): $workspaces $windows"
      exit 1
    fi
    if [[ $active != true ]] && (( count > 0 )); then
      echo "$1: $title is on an inactive workspace but shows on $output ($count px): $workspaces $windows"
      exit 1
    fi
  done < <(jq -r '.[] | "\(.title) \(.workspace) \(.output)"' <<< "$windows")
}

workspace_of() {
  local id
  id=$(window_by_title "$1" | jq -r .workspace)
  "$UMBRIEL" workspaces --json | jq -r --arg id "$id" '.[] | select(.id == $id) | "\(.output) \(.name)"'
}

active_on() {
  "$UMBRIEL" workspaces --json | jq -r --arg out "$1" '.[] | select(.output == $out and .active) | .name'
}

# A dynamic output beside a global one.
configure '
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
workspaces = ["chat", "music"]
layout.mode = "master"'
pointer_on HEADLESS-1
spawn ws1
"$UMBRIEL" msg workspace-switch --index 2 --output HEADLESS-1 > /dev/null
spawn ws2
"$UMBRIEL" msg workspace-switch chat > /dev/null
"$UMBRIEL" msg workspace-switch music --pull > /dev/null
spawn music
expect_consistent "music opened on its home output"

pointer_on HEADLESS-1
"$UMBRIEL" msg workspace-switch music --pull > /dev/null
expect_consistent "music pulled onto the dynamic output"
[[ $(workspace_of music) == "HEADLESS-1 music" ]] || { echo "music was not pulled: $(workspace_of music)"; exit 1; }
[[ $(workspace_of ws1) == "HEADLESS-1 1" && $(workspace_of ws2) == "HEADLESS-1 2" ]] \
  || { echo "the dynamic strip lost or relabelled its workspaces: $("$UMBRIEL" workspaces --json)"; exit 1; }
[[ $(active_on HEADLESS-2) == chat ]] || { echo "HEADLESS-2 did not return to chat: $("$UMBRIEL" workspaces --json)"; exit 1; }

pointer_on HEADLESS-2
"$UMBRIEL" msg workspace-switch music --pull > /dev/null
expect_consistent "music pulled back while chat stays"
[[ $(workspace_of music) == "HEADLESS-2 music" ]] || { echo "music was not pulled back: $(workspace_of music)"; exit 1; }
if ! "$UMBRIEL" workspaces --json | jq -e 'any(.[]; .name == "chat" and .output == "HEADLESS-2")' > /dev/null; then
  echo "pulling music back sent chat away: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
[[ $(active_on HEADLESS-1) == 2 ]] || { echo "HEADLESS-1 did not return to ws2: $("$UMBRIEL" workspaces --json)"; exit 1; }

"$UMBRIEL" msg workspace-switch --index 2 --output HEADLESS-1 > /dev/null
expect_consistent "the dynamic output switched back to ws2"

# Two global outputs that pull on every switch.
configure '
[workspaces]
cross_output_switch = "pull"
[output.HEADLESS-1]
position = [0, 0]
workspaces = "global"
[output.HEADLESS-2]
position = [1280, 0]
workspaces = "global"'
expect_consistent "both outputs became global"
pointer_on HEADLESS-1
"$UMBRIEL" msg workspace-switch 7 --create > /dev/null
spawn one
pointer_on HEADLESS-2
"$UMBRIEL" msg workspace-switch 8 --create > /dev/null
spawn two
expect_consistent "7 and 8 hold a window each"

"$UMBRIEL" msg workspace-switch 7 > /dev/null
expect_consistent "7 pulled onto HEADLESS-2 while 8 stays"
[[ $(workspace_of one) == "HEADLESS-2 7" && $(workspace_of two) == "HEADLESS-2 8" ]] \
  || { echo "pulling 7 moved more than 7: $(workspace_of one) / $(workspace_of two)"; exit 1; }

"$UMBRIEL" msg workspace-switch 9 --create > /dev/null
expect_consistent "an empty 9 created on HEADLESS-2"
"$UMBRIEL" msg workspace-switch 8 > /dev/null
expect_consistent "8 pulled onto HEADLESS-2 while 9 was empty"
"$UMBRIEL" msg window-move-to-workspace 7 > /dev/null
expect_consistent "two moved to 7"

echo "pulls move only the pulled workspace and keep windows visible exactly on active workspaces"
