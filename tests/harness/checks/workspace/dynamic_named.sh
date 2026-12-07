#!/usr/bin/env bash
# harness: outputs=2
# Named workspace declarations materialize single session-unique persistent entries inside dynamic inventories,
# keeping stable IDs through layout reloads, removal, readdition, window placement, and scratchpad restore.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly BASELINE="$(< "$UMBRIEL_CONFIG")"

write_config() {
  local numeric_layout=$1 numeric_state=$2 right_output=$3 global_state=${4:-present}
  local next_config="${UMBRIEL_CONFIG}.next"
  printf '%s\n' "$BASELINE" > "$next_config"
  cat >> "$next_config" <<'EOF'

[animation]
enabled = false

[layout]
mode = "scrolling"

[output.HEADLESS-1]
workspaces = "dynamic"

[output.HEADLESS-2]
workspaces = "dynamic"
EOF
  if [[ $numeric_state == present ]]; then
    cat >> "$next_config" <<EOF

[[workspace]]
name = "2"
home_output = "HEADLESS-1"
layout.mode = "$numeric_layout"
EOF
  fi
  if [[ $global_state == present ]]; then
    cat >> "$next_config" <<'EOF'

[[workspace]]
name = "GLOBAL"
home_output = "HEADLESS-1"
EOF
  fi
  cat >> "$next_config" <<EOF

[[workspace]]
name = "RIGHT"
home_output = "$right_output"
EOF
  cat >> "$next_config" <<'EOF'

[[workspace]]
index = 2
output = "HEADLESS-1"
layout.mode = "dwindle"

[[window_rule]]
match.app_id = "^dynamic-position-two$"
default_output = "HEADLESS-1"
default_workspace = 2

[[window_rule]]
match.app_id = "^dynamic-name-two$"
default_output = "HEADLESS-1"
default_workspace = "2"
default_focused = false

[[window_rule]]
match.app_id = "^dynamic-right$"
default_workspace = "RIGHT"
default_focused = false
EOF
  mv "$next_config" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
}

workspace_id() {
  "$UMBRIEL" workspaces --json | jq -r --arg output "$1" --arg name "$2" \
    '.[] | select(.output == $output and .name == $name) | .id'
}

expect_inventory() {
  local label=$1 left_expected=$2 right_expected=$3 snapshot=
  for _ in $(seq 60); do
    snapshot=$("$UMBRIEL" workspaces --json)
    if jq -e --argjson left "$left_expected" --argjson right "$right_expected" '
      ([.[] | select(.output == "HEADLESS-1") | [.name, .index, .layout]] == $left)
      and ([.[] | select(.output == "HEADLESS-2") | [.name, .index, .layout]] == $right)
    ' <<< "$snapshot" > /dev/null; then
      return 0
    fi
    sleep 0.05
  done
  echo "$label: dynamic named inventory did not settle: $snapshot"
  exit 1
}

wait_for_focused_workspace() {
  local expected=$1 snapshot=
  for _ in $(seq 60); do
    snapshot=$("$UMBRIEL" workspaces --json)
    if jq -e --arg id "$expected" 'any(.[]; .id == $id and .focused)' <<< "$snapshot" > /dev/null; then
      return 0
    fi
    sleep 0.05
  done
  echo "expected workspace $expected to be focused, got: $snapshot"
  exit 1
}

wait_for_window_workspace() {
  local title=$1 expected=$2 snapshot=
  for _ in $(seq 60); do
    snapshot=$("$UMBRIEL" windows --json)
    if jq -e --arg title "$title" --arg id "$expected" \
      'any(.[]; .title == $title and .workspace == $id)' <<< "$snapshot" > /dev/null; then
      return 0
    fi
    sleep 0.05
  done
  echo "expected window $title on workspace $expected, got: $snapshot"
  exit 1
}

destroy_window() {
  local title=$1 pid=$2
  kill "$pid" 2>/dev/null || true
  wait "$pid" 2>/dev/null || true
  for _ in $(seq 60); do
    if ! "$UMBRIEL" windows --json | jq -e --arg title "$title" 'any(.[]; .title == $title)' > /dev/null; then
      return 0
    fi
    sleep 0.05
  done
  echo "window $title did not close"
  exit 1
}

expect_stable_id() {
  local output=$1 name=$2 expected=$3 actual
  actual=$(workspace_id "$output" "$name")
  if [[ $actual != "$expected" ]]; then
    echo "expected $output/$name to retain id $expected, got '$actual': $("$UMBRIEL" workspaces --json)"
    exit 1
  fi
}

expect_missing_id() {
  local id=$1 label=$2
  if "$UMBRIEL" workspaces --json | jq -e --arg id "$id" 'any(.[]; .id == $id)' > /dev/null; then
    echo "$label: expected workspace id $id to be removed: $("$UMBRIEL" workspaces --json)"
    exit 1
  fi
}

expect_named_state() {
  local id=$1 expected=$2
  if ! "$UMBRIEL" workspaces --json | jq -e --arg id "$id" --argjson expected "$expected" \
    'any(.[]; .id == $id and .named == $expected)' > /dev/null; then
    echo "expected workspace $id to have named=$expected: $("$UMBRIEL" workspaces --json)"
    exit 1
  fi
}

# Initial materialization: anonymous sentinels carry their positions; only a name in the same strip is skipped.
write_config master present HEADLESS-2
expect_inventory "initial materialization" \
  '[["2",1,"master"],["GLOBAL",2,"dwindle"],["3",3,"scrolling"]]' \
  '[["RIGHT",1,"scrolling"],["2",2,"scrolling"]]'

numeric_id=$(workspace_id HEADLESS-1 2)
global_id=$(workspace_id HEADLESS-1 GLOBAL)
right_id=$(workspace_id HEADLESS-2 RIGHT)
left_sentinel_id=$(workspace_id HEADLESS-1 3)
right_sentinel_id=$(workspace_id HEADLESS-2 2)

if [[ -z $numeric_id || -z $global_id || -z $right_id || -z $left_sentinel_id || -z $right_sentinel_id ]]; then
  echo "initial workspaces missing ids: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
expect_named_state "$numeric_id" true
expect_named_state "$global_id" true
expect_named_state "$right_id" true
expect_named_state "$left_sentinel_id" false
expect_named_state "$right_sentinel_id" false

# Bare "2" resolves the global named workspace "2" at slot 1.
"$UMBRIEL" msg workspace-switch 2 > /dev/null
wait_for_focused_workspace "$numeric_id"

# A TOML string window target resolves the exact numeric name rather than positional slot 2.
"$UMBRIEL" msg workspace-switch GLOBAL > /dev/null
wait_for_focused_workspace "$global_id"
APP_ID=dynamic-name-two "$CLIENT" dynamic-name-two 800 600 \
  > "$UMBRIEL_RUNTIME_DIR/dynamic-name-two.log" 2>&1 &
dynamic_name_pid=$!
wait_for_window_workspace dynamic-name-two "$numeric_id"
destroy_window dynamic-name-two "$dynamic_name_pid"

# Without an explicit output, a global name selects its owning output.
APP_ID=dynamic-right "$CLIENT" dynamic-right 800 600 \
  > "$UMBRIEL_RUNTIME_DIR/dynamic-right.log" 2>&1 &
dynamic_right_pid=$!
wait_for_window_workspace dynamic-right "$right_id"
destroy_window dynamic-right "$dynamic_right_pid"

# Leaving the empty named workspace keeps it persistent with the same ID.
"$UMBRIEL" msg workspace-switch GLOBAL > /dev/null
wait_for_focused_workspace "$global_id"
expect_inventory "empty named persistence" \
  '[["2",1,"master"],["GLOBAL",2,"dwindle"],["3",3,"scrolling"]]' \
  '[["RIGHT",1,"scrolling"],["2",2,"scrolling"]]'
expect_stable_id HEADLESS-1 2 "$numeric_id"
expect_stable_id HEADLESS-1 3 "$left_sentinel_id"

# An integer window-rule target remains positional: slot 2 is GLOBAL, while string "2" is slot 1.
"$UMBRIEL" msg workspace-switch 2 > /dev/null
wait_for_focused_workspace "$numeric_id"
APP_ID=dynamic-position-two "$CLIENT" dynamic-position-two 800 600 \
  > "$UMBRIEL_RUNTIME_DIR/dynamic-position-two.log" 2>&1 &
wait_for_window_workspace dynamic-position-two "$global_id"

# A layout-only reload updates the named rule without replacing named workspaces or sentinels.
write_config scrolling present HEADLESS-2
expect_inventory "layout-only reload" \
  '[["2",1,"scrolling"],["GLOBAL",2,"dwindle"],["3",3,"scrolling"]]' \
  '[["RIGHT",1,"scrolling"],["2",2,"scrolling"]]'
expect_stable_id HEADLESS-1 2 "$numeric_id"
expect_stable_id HEADLESS-1 GLOBAL "$global_id"
expect_stable_id HEADLESS-2 RIGHT "$right_id"
expect_stable_id HEADLESS-1 3 "$left_sentinel_id"
expect_stable_id HEADLESS-2 2 "$right_sentinel_id"

# Removing the empty inactive numeric name prunes it while keeping unrelated IDs intact.
"$UMBRIEL" msg workspace-switch GLOBAL > /dev/null
wait_for_focused_workspace "$global_id"
write_config scrolling absent HEADLESS-2
expect_inventory "named declaration removal" \
  '[["GLOBAL",1,"scrolling"],["2",2,"dwindle"]]' \
  '[["RIGHT",1,"scrolling"],["2",2,"scrolling"]]'
expect_missing_id "$numeric_id" "named declaration removal"
expect_stable_id HEADLESS-1 GLOBAL "$global_id"
expect_stable_id HEADLESS-2 RIGHT "$right_id"
expect_stable_id HEADLESS-1 2 "$left_sentinel_id"
expect_stable_id HEADLESS-2 2 "$right_sentinel_id"

# Readding the declaration creates a fresh named workspace without disturbing existing IDs.
write_config scrolling present HEADLESS-2
expect_inventory "named declaration readdition" \
  '[["2",1,"scrolling"],["GLOBAL",2,"dwindle"],["3",3,"scrolling"]]' \
  '[["RIGHT",1,"scrolling"],["2",2,"scrolling"]]'
readded_numeric_id=$(workspace_id HEADLESS-1 2)
if [[ -z $readded_numeric_id || $readded_numeric_id == "$numeric_id" || $readded_numeric_id == "$left_sentinel_id" ]]; then
  echo "readded workspace did not get a fresh id: $readded_numeric_id"
  exit 1
fi
expect_stable_id HEADLESS-1 GLOBAL "$global_id"
expect_stable_id HEADLESS-2 RIGHT "$right_id"

# Removing a populated declaration demotes it to non-persistent RuntimeNamed so it survives with its windows.
"$UMBRIEL" msg workspace-switch 2 > /dev/null
wait_for_focused_workspace "$readded_numeric_id"
write_config scrolling present HEADLESS-2 absent
expect_stable_id HEADLESS-1 GLOBAL "$global_id"
wait_for_window_workspace dynamic-position-two "$global_id"
if ! "$UMBRIEL" workspaces --json | jq -e --arg id "$global_id" \
  'any(.[]; .id == $id and .named and (.persistent | not))' > /dev/null; then
  echo "demoted populated workspace did not become non-persistent: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

echo "dynamic named workspaces preserve global identities through reload, placement, demotion, and pruning"
