#!/usr/bin/env bash
# harness: outputs=2
# The monitors a suspend takes away are destroyed outright, not disabled, and they come back as new outputs carrying
# the same names. Windows must find their way home across that too.
set -euo pipefail

readonly WORKSPACE="${UMBRIEL_WORKSPACE_CLIENT:-./build-debug/tests/workspace-client}"
readonly FOREIGN_TOPLEVEL="${UMBRIEL_FOREIGN_TOPLEVEL_CLIENT:-./build-debug/tests/foreign-toplevel-client}"
readonly BASELINE="$(< "$UMBRIEL_CONFIG")"

spawn_client() {
  "$UMBRIEL_UNMAP_CLIENT" "$1" 800 600 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
}

wait_for_count() {
  local expected=$1 count=
  for _ in $(seq 40); do
    count=$("$UMBRIEL" windows --json | jq 'length')
    [[ $count == "$expected" ]] && return 0
    sleep 0.25
  done
  echo "expected $expected window(s), got $count"
  return 1
}

field_of() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg field "$2" '.[] | select(.title == $title) | .[$field]'
}

workspace_of() { field_of "$1" workspace; }

workspace_named_for_window() {
  local workspace
  workspace=$(workspace_of "$1")
  "$UMBRIEL" workspaces --json | jq -r --arg id "$workspace" '.[] | select(.id == $id) | .named'
}

home_of() {
  local workspace=
  workspace=$(workspace_of "$1")
  [[ -z $workspace ]] && return 0
  local output
  output=$("$UMBRIEL" windows --json | jq -r --arg title "$1" '.[] | select(.title == $title) | .output')
  printf '%s/%s' "$output" "$("$WORKSPACE" --all | awk -F'\t' -v id="$workspace" '$1 == id { print $2 }')"
}

wait_for_home() {
  local title=$1 expected=$2 home=
  for _ in $(seq 40); do
    home=$(home_of "$title")
    [[ $home == "$expected" ]] && return 0
    sleep 0.1
  done
  echo "expected '$title' on '$expected', got '$home'"
  return 1
}

move_to_workspace() {
  local title=$1 selector=$2
  "$UMBRIEL" msg window-focus "$(field_of "$title" id)" > /dev/null
  "$UMBRIEL" msg window-move-to-workspace --index "${selector%%/*}" --output "${selector#*/}" > /dev/null
  wait_for_home "$title" "${selector#*/}/${selector%%/*}"
}

wait_for_output() {
  local title=$1 output=$2 home=
  for _ in $(seq 40); do
    home=$(home_of "$title")
    [[ $home == "$output"/* ]] && return 0
    sleep 0.1
  done
  echo "expected '$title' on an output '$output' workspace, got '$home'"
  return 1
}

active_workspace_on() {
  "$UMBRIEL" workspaces --json | jq -r --arg out "$1" '.[] | select(.output == $out and .active) | .name'
}

wait_for_active_workspace() {
  local output=$1 expected=$2 active=
  for _ in $(seq 40); do
    active=$(active_workspace_on "$output")
    [[ $active == "$expected" ]] && return 0
    sleep 0.1
  done
  echo "expected '$output' to return to active workspace '$expected', got '$active'"
  return 1
}

# Two windows on one output and one on the other, the same shape 625 uses, on dynamic workspaces.
spawn_client hotplug-first
wait_for_count 1
move_to_workspace hotplug-first 1/HEADLESS-1
spawn_client hotplug-second
wait_for_count 2
move_to_workspace hotplug-second 2/HEADLESS-1
spawn_client hotplug-other
wait_for_count 3
move_to_workspace hotplug-other 1/HEADLESS-2
"$UMBRIEL" msg workspace-switch --index 3 --output HEADLESS-1 > /dev/null
"$FOREIGN_TOPLEVEL" hotplug-first HEADLESS-1
"$FOREIGN_TOPLEVEL" hotplug-second HEADLESS-1

# Unplug everything. Destroying the last output leaves the windows with no workspace at all.
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
for window in hotplug-first hotplug-second hotplug-other; do
  wait_for_home "$window" ''
done

# Make the recreated first output start with a configured numeric name at the saved anonymous position. Restoration
# must insert anonymous workspaces for the displaced homes instead of placing those windows on the configured name.
{
  printf '%s\n' "$BASELINE"
  printf '\n[[workspace]]\nname = "1"\nhome_output = "HEADLESS-1"\n'
} > "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

# Plug the monitors back in one at a time, under the names they had before.
created=$("$UMBRIEL" output-create HEADLESS-2)
if [[ $created != HEADLESS-2 ]]; then
  echo "expected the new output to be named HEADLESS-2, got '$created'"
  exit 1
fi
wait_for_home hotplug-other HEADLESS-2/2
wait_for_output hotplug-first HEADLESS-2
wait_for_output hotplug-second HEADLESS-2

"$UMBRIEL" output-create HEADLESS-1 > /dev/null
wait_for_home hotplug-first HEADLESS-1/2
wait_for_home hotplug-second HEADLESS-1/3
wait_for_home hotplug-other HEADLESS-2/1
wait_for_active_workspace HEADLESS-1 4
if [[ $(workspace_named_for_window hotplug-first) != false \
      || $(workspace_named_for_window hotplug-second) != false ]]; then
  echo "anonymous hotplug homes were restored onto the configured numeric name: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
if [[ $("$UMBRIEL" workspaces --json | jq \
      '[.[] | select(.output == "HEADLESS-1" and .name == "1" and .named)] | length') != 1 ]]; then
  echo "recreated output lost its configured numeric name: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
# Workspace 2 was neither the recreated group's initial workspace nor its
# restored active workspace. Foreign-toplevel clients must learn this membership
# without making the user visit the restored workspace first.
"$FOREIGN_TOPLEVEL" hotplug-second HEADLESS-1

# Destroy the last output while its dynamic inventory contains both named and anonymous workspaces.
spawn_client hotplug-named
wait_for_count 4
"$UMBRIEL" msg window-focus "$(field_of hotplug-named id)" > /dev/null
"$UMBRIEL" msg window-move-to-workspace 1 > /dev/null
wait_for_home hotplug-named HEADLESS-1/1
readonly NAMED_ID="$(workspace_of hotplug-named)"
"$UMBRIEL" msg workspace-switch --index 3 --output HEADLESS-1 > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null

status=0
error=$("$UMBRIEL" msg window-focus-left 2>&1 > "$UMBRIEL_RUNTIME_DIR/directional-focus.out") || status=$?
if [[ $status != 1 || $error != "error: no active workspace" || -s $UMBRIEL_RUNTIME_DIR/directional-focus.out ]]; then
  echo "directional focus after complete output loss: status=$status error=[$error]"
  exit 1
fi

# A detached named workspace must retain its identity and views while there are no outputs.
workspaces=$("$UMBRIEL" workspaces --json)
if ! jq -e --arg id "$NAMED_ID" '
  any(.[]; .id == $id and .named and .name == "1" and .output == null and .window_count == 1)
' <<< "$workspaces" > /dev/null || [[ $(workspace_of hotplug-named) != "$NAMED_ID" ]]; then
  echo "named workspace lost its identity or window during complete output loss: $workspaces"
  exit 1
fi

"$UMBRIEL" output-create HEADLESS-1 > /dev/null
"$UMBRIEL" output-create HEADLESS-2 > /dev/null
wait_for_home hotplug-named HEADLESS-1/1
wait_for_home hotplug-first HEADLESS-1/2
wait_for_home hotplug-second HEADLESS-1/3
wait_for_home hotplug-other HEADLESS-2/1
[[ $(workspace_of hotplug-named) == "$NAMED_ID" ]]

echo "named and anonymous windows came home across complete output loss without losing their workspaces"
