#!/usr/bin/env bash
# harness: outputs=3
# Evacuated global named workspaces retain their immutable IDs and home outputs across removal, dynamic reloads,
# opening rules, and scratchpad round-trips, returning to their own homes when outputs reconnect.
set -euo pipefail

readonly BASELINE="$(< "$UMBRIEL_CONFIG")"
readonly SETTINGS='
[animation]
enabled = false

[output.HEADLESS-1]
position = [0, 0]
workspaces = ["alpha", "unique"]

[output.HEADLESS-2]
position = [1280, 0]
workspaces = ["beta"]

[output.HEADLESS-3]
position = [2560, 0]
workspaces = "dynamic"

[[workspace]]
home_output = "HEADLESS-3"
name = "local"

[[window_rule]]
match.title = "^route-alpha$"
default_workspace = "alpha"

[[window_rule]]
match.title = "^route-unique$"
default_workspace = "unique"'

write_config() {
  printf '%s\n%s\n' "$BASELINE" "$SETTINGS" > "$UMBRIEL_CONFIG"
  if [[ $1 == native ]]; then
    cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[workspace]]
home_output = "HEADLESS-3"
name = "gamma"
EOF
  fi
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle
}

field() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg field "$2" \
    '.[] | select(.title == $title) | .[$field]'
}

spawn() {
  local title=$1 selector=$2 count=$3 place=${4:-true} id
  "$UMBRIEL" msg workspace-switch "$selector" > /dev/null
  "$UMBRIEL_UNMAP_CLIENT" "$title" 800 600 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq 'length') == "$count" ]] && break
    sleep 0.05
  done
  id=$(field "$title" id)
  if [[ -z $id ]]; then
    echo "window '$title' did not map: $(< "$UMBRIEL_RUNTIME_DIR/$title.log")"
    return 1
  fi
  if [[ $place == true ]]; then
    "$UMBRIEL" msg window-focus "$id" > /dev/null
    "$UMBRIEL" msg window-move-to-workspace "$selector" > /dev/null
  fi
}

expect_selected() {
  local selector=$1 expected=$2 workspaces
  "$UMBRIEL" msg workspace-switch "$selector" > /dev/null
  workspaces=$("$UMBRIEL" workspaces --json)
  if ! jq -e --arg expected "$expected" 'any(.[]; .id == $expected and .focused)' \
      <<< "$workspaces" > /dev/null; then
    echo "selector '$selector' did not focus workspace $expected: $workspaces"
    return 1
  fi
}

expect_refuges() {
  local phase=$1 workspaces
  workspaces=$("$UMBRIEL" workspaces --json)
  if [[ $FIRST == "$SECOND" || $FIRST == "$LOCAL" || $SECOND == "$LOCAL" ]] || \
      ! jq -e --arg first "$FIRST" --arg second "$SECOND" --arg unique "$UNIQUE" --arg local "$LOCAL" '
        any(.[]; .id == $first and .output == "HEADLESS-3" and .name == "alpha" and .named) and
        any(.[]; .id == $second and .output == "HEADLESS-3" and .name == "beta" and .named) and
        any(.[]; .id == $unique and .output == "HEADLESS-3" and .name == "unique" and .named) and
        any(.[]; .id == $local and .name == "local" and .named)
      ' <<< "$workspaces" > /dev/null; then
    echo "$phase merged, renamed, or replaced an evacuated or native workspace: $workspaces"
    return 1
  fi
  expect_selected alpha "$FIRST"
  expect_selected beta "$SECOND"
  expect_selected unique "$UNIQUE"
}

scratchpad_round_trip() {
  local title=$1 expected=$2 actual
  "$UMBRIEL" msg window-focus "$(field "$title" id)" > /dev/null
  "$UMBRIEL" msg window-move-to-scratchpad > /dev/null
  "$UMBRIEL" settle
  "$UMBRIEL" msg window-focus "$(field "$title" id)" > /dev/null
  "$UMBRIEL" msg window-restore-from-scratchpad > /dev/null
  "$UMBRIEL" settle
  actual=$(field "$title" workspace)
  if [[ $actual != "$expected" ]]; then
    echo "scratchpad return for '$title' expected $expected, got $actual: $("$UMBRIEL" windows --json)"
    return 1
  fi
}

write_config refugees
spawn first alpha 1
spawn first-peer alpha 2
spawn unique unique 3
spawn second beta 4
spawn local local 5
readonly LOCAL="$(field local workspace)"
readonly FIRST="$(field first workspace)"
readonly SECOND="$(field second workspace)"
readonly UNIQUE="$(field unique workspace)"

"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL" settle
expect_refuges removal

write_config refugees
expect_refuges dynamic-reload

# Opening rules resolve directly to the evacuated global workspaces.
spawn route-alpha local 6 false
spawn route-unique local 7 false
if [[ $(field route-alpha workspace) != "$FIRST" || $(field route-unique workspace) != "$UNIQUE" ]]; then
  echo "opening rules did not resolve the evacuated named workspaces: $("$UMBRIEL" windows --json)"
  exit 1
fi

write_config native
expect_refuges add-native-declaration
scratchpad_round_trip first "$FIRST"
scratchpad_round_trip second "$SECOND"

write_config refugees
expect_refuges remove-native-declaration

"$UMBRIEL" msg window-focus "$(field first id)" > /dev/null
"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
"$UMBRIEL" output-create HEADLESS-1 > /dev/null
"$UMBRIEL" msg window-focus "$(field first id)" > /dev/null
"$UMBRIEL" msg window-restore-from-scratchpad > /dev/null
if [[ $(field first workspace) != "$FIRST" || $(field first output) != HEADLESS-1 ]]; then
  echo "scratchpad return ignored the original workspace after its output reconnected: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" output-create HEADLESS-2 > /dev/null
"$UMBRIEL" settle
windows=$("$UMBRIEL" windows --json)
if ! jq -e --arg local "$LOCAL" --arg first "$FIRST" --arg second "$SECOND" --arg unique "$UNIQUE" '
  all(.[];
    if .title == "local" then .workspace == $local and .output == "HEADLESS-3"
    elif .title == "second" then .workspace == $second and .output == "HEADLESS-2"
    elif .title == "unique" or .title == "route-unique" then .workspace == $unique and .output == "HEADLESS-1"
    else .workspace == $first and .output == "HEADLESS-1" end)
' <<< "$windows" > /dev/null; then
  echo "evacuated global workspaces or rule-routed arrivals returned to the wrong output: $windows"
  exit 1
fi

echo "dynamic declarations, selectors, opening rules, and scratchpad returns kept evacuated global workspaces independent"
