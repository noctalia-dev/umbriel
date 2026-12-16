#!/usr/bin/env bash
# harness: outputs=2
# The default dynamic inventory restores windows and active selection to a
# returning physical monitor even when its connector changes.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
msg() { "$UMBRIEL" msg "$@" > /dev/null; }
field() { "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg field "$2" '.[] | select(.title == $title) | .[$field]'; }
workspace_output() { "$UMBRIEL" workspaces --json | jq -r --arg id "$1" '.[] | select(.id == $id) | .output'; }
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
[output.HEADLESS-3]
position = [1280, 0]
[[workspace]]
name = "CHAT"
home_output = "HEADLESS-2"
CONFIG
msg config-reload
"$UMBRIEL" output-identity-test HEADLESS-2 HP E27 A > /dev/null
msg workspace-switch CHAT
"$UMBRIEL_UNMAP_CLIENT" dynamic-first 800 600 > "$UMBRIEL_RUNTIME_DIR/first.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/first.log" mapped 1
"$UMBRIEL_UNMAP_CLIENT" dynamic-scratch 800 600 > "$UMBRIEL_RUNTIME_DIR/scratch.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/scratch.log" mapped 1
msg workspace-switch --index 2 --output HEADLESS-2
msg workspace-set-layout master
"$UMBRIEL_UNMAP_CLIENT" dynamic-second 800 600 > "$UMBRIEL_RUNTIME_DIR/second.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/second.log" mapped 1
"$UMBRIEL" settle
named_id=$(field dynamic-first workspace)
[[ $(workspace_output "$named_id") == HEADLESS-2 ]]
[[ $(workspace_output "$(field dynamic-second workspace)") == HEADLESS-2 ]]
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
"$UMBRIEL" settle
first=$(field dynamic-first workspace)
second=$(field dynamic-second workspace)
[[ $(workspace_output "$first") == HEADLESS-1 && $(workspace_output "$second") == HEADLESS-1 && $first != "$second" ]] || {
  echo "dynamic workspaces did not evacuate separately: first=$first second=$second"; exit 1;
}
# A window put into a scratchpad while evacuated keeps the same saved home.
msg window-focus "$(field dynamic-scratch id)"
msg window-move-to-scratchpad
[[ $(field dynamic-scratch scratchpad) == default ]]
"$UMBRIEL" output-create HEADLESS-3 > /dev/null
"$UMBRIEL" output-identity-test HEADLESS-3 HP E27 A > /dev/null
"$UMBRIEL" settle
first=$(field dynamic-first workspace)
second=$(field dynamic-second workspace)
[[ $first == "$named_id" && $(workspace_output "$first") == HEADLESS-3 && $(workspace_output "$second") == HEADLESS-3 && $first != "$second" ]] || {
  echo "dynamic workspaces did not return separately: first=$first second=$second"; exit 1;
}
"$UMBRIEL" workspaces --json | jq -e --arg second "$second" '
  any(.[]; .id == $second and .output == "HEADLESS-3" and .active and .layout == "master")' > /dev/null
"$UMBRIEL" workspaces --json | jq -e --arg first "$first" '
  any(.[]; .id == $first and .output == "HEADLESS-3" and .named and .name == "CHAT")' > /dev/null || {
  echo "connector-scoped named workspace did not retain its name on the returning monitor"; exit 1;
}
msg scratchpad-toggle
msg window-restore-from-scratchpad
"$UMBRIEL" settle
[[ $(field dynamic-scratch workspace) == "$first" ]] || {
  echo "scratchpad window did not return to its saved workspace: $(field dynamic-scratch workspace)"; exit 1;
}
printf '%s\n' 'default dynamic workspaces and selection returned to the original monitor on a different connector'

# An empty selected named workspace has no windows to carry its identity. It
# must still return and be selected on the new connector.
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output.HEADLESS-4]
position = [1280, 0]
[[workspace]]
name = "EMPTY"
home_output = "HEADLESS-3"
CONFIG
msg config-reload
msg workspace-switch EMPTY
"$UMBRIEL" output-destroy HEADLESS-3 > /dev/null
"$UMBRIEL" output-create HEADLESS-4 > /dev/null
"$UMBRIEL" output-identity-test HEADLESS-4 HP E27 A > /dev/null
"$UMBRIEL" settle
snapshot=$("$UMBRIEL" workspaces --json)
jq -e 'any(.[]; .output == "HEADLESS-4" and .name == "EMPTY" and .named and .active)' <<< "$snapshot" > /dev/null || {
  echo "empty selected workspace did not return to its monitor: $snapshot"; exit 1;
}
printf '%s\n' 'an empty selected named workspace was restored and reselected on the returning monitor'
