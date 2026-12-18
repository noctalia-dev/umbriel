#!/usr/bin/env bash
# harness: outputs=2
# On "global" outputs every workspace carries a unique global name: anonymous workspaces left by a reload take free
# numbers, a window's workspace keeps its name while others are created and pruned, and an output whose last workspace
# leaves takes a fallback number no other workspace uses.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[output.HEADLESS-1]
workspaces = "global"

[output.HEADLESS-2]
workspaces = "global"
EOF
"$UMBRIEL" msg config-reload > /dev/null

expect_global_names() {
  local workspaces
  workspaces=$("$UMBRIEL" workspaces --json)
  if ! jq -e 'all(.[]; .named) and ([.[].name] | length == (unique | length))' <<< "$workspaces" > /dev/null; then
    echo "$1: workspaces are not all uniquely named: $workspaces"
    exit 1
  fi
}

name_of_window_workspace() {
  local id
  id=$(window_by_title "$1" | jq -r .workspace)
  "$UMBRIEL" workspaces --json | jq -r --arg id "$id" '.[] | select(.id == $id) | .name'
}

expect_global_names "after reload"

foot --title=global-a sh -c 'sleep 120' > /dev/null 2>&1 &
await_window global-a
a_name=$(name_of_window_workspace global-a)
a_output=$(window_by_title global-a | jq -r .output)

"$UMBRIEL" msg workspace-switch 7 --create > /dev/null
expect_global_names "after creating 7"
"$UMBRIEL" msg workspace-switch "$a_name" > /dev/null
expect_global_names "after leaving the empty 7"
if "$UMBRIEL" workspaces --json | jq -e 'any(.[]; .name == "7")' > /dev/null; then
  echo "the empty runtime workspace 7 was not pruned after leaving it: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
if [[ $(name_of_window_workspace global-a) != "$a_name" ]]; then
  echo "global-a's workspace changed its name from $a_name: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

other_output=HEADLESS-1
[[ $a_output == HEADLESS-1 ]] && other_output=HEADLESS-2
"$UMBRIEL" msg workspace-move-to-output "$other_output" "$a_name" > /dev/null
expect_global_names "after moving the window's workspace away"
if [[ $(name_of_window_workspace global-a) != "$a_name" ]]; then
  echo "the moved workspace changed its name from $a_name: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
if ! "$UMBRIEL" workspaces --json | jq -e --arg out "$a_output" 'any(.[]; .output == $out)' > /dev/null; then
  echo "$a_output kept no workspace after its last one left: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

# Pulling an active global workspace onto a dynamic output brings it over without swapping: the dynamic output's
# occupied anonymous workspace belongs to its strip and stays, and no name is duplicated.
sed -i '0,/^workspaces = "global"$/{//d}' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
free=$("$UMBRIEL" workspaces --json | jq -r '[.[] | select(.named) | .name] as $used | first(range(1; 100) | tostring | select(. as $n | $used | index($n) | not))')
"$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-2 > /dev/null
"$UMBRIEL" msg workspace-switch "$free" --create > /dev/null
foot --title=global-pulled sh -c 'sleep 120' > /dev/null 2>&1 &
await_window global-pulled
"$UMBRIEL" msg workspace-switch --index 64 --output HEADLESS-1 > /dev/null
foot --title=global-local sh -c 'sleep 120' > /dev/null 2>&1 &
await_window global-local
if [[ $(window_by_title global-local | jq -r .output) != HEADLESS-1 ]] \
  || [[ $(name_of_window_workspace global-pulled) != "$free" ]]; then
  echo "pull setup did not place the windows: $("$UMBRIEL" workspaces --json) $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg workspace-switch "$free" --pull > /dev/null

if ! "$UMBRIEL" workspaces --json | jq -e '[.[] | select(.named) | .name] | length == (unique | length)' > /dev/null; then
  echo "pulling $free left duplicate names: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
if [[ $(window_by_title global-pulled | jq -r .output) != HEADLESS-1 ]] \
  || [[ $(window_by_title global-local | jq -r .output) != HEADLESS-1 ]] \
  || [[ $(name_of_window_workspace global-pulled) != "$free" ]]; then
  echo "the pull did not bring $free over while keeping the anonymous workspace home: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

# A powered-off output keeps its workspaces, so their names stay claimed: --create elsewhere reaches the existing
# workspace instead of making a second one with the same name. Automatic placement never sends a window there.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^dpms-ruled$"
default_workspace = "50"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-2 > /dev/null
"$UMBRIEL" msg workspace-switch 50 --create > /dev/null
"$UMBRIEL" msg dpms-off HEADLESS-2 > /dev/null
"$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-1 > /dev/null
foot --title=dpms-ruled sh -c 'sleep 120' > /dev/null 2>&1 &
await_window dpms-ruled
if [[ $(window_by_title dpms-ruled | jq -r .output) != HEADLESS-1 ]]; then
  echo "a default_workspace rule placed a window on the powered-off output: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg workspace-switch 50 --create > /dev/null || true
"$UMBRIEL" msg dpms-on HEADLESS-2 > /dev/null
"$UMBRIEL" settle > /dev/null
if [[ $("$UMBRIEL" workspaces --json | jq '[.[] | select(.name == "50")] | length') != 1 ]]; then
  echo "--create during DPMS duplicated workspace 50: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

echo "global outputs keep unique, stable global names through reloads, creation, pruning, and moves"
