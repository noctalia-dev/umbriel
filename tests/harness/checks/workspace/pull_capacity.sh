#!/usr/bin/env bash
# harness: outputs=2
# Pulling a workspace that does not exist yet to an output without room fails and changes nothing: it is not created on
# another output instead. With one place left it is created here.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
capture_config
readonly BASE=$(< "$UMBRIEL_CONFIG")

configure() {
  printf '%s\n%s\n' "$BASE" "$1" > "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
  local count
  count=$("$UMBRIEL" workspaces --json | jq '[.[] | select(.output == "HEADLESS-1")] | length')
  [[ $count == "$2" ]] || { echo "HEADLESS-1 has $count workspaces instead of $2"; exit 1; }
}

state() {
  "$UMBRIEL" settle > /dev/null
  "$UMBRIEL" workspaces --json | jq -c 'map([.id, .name, .output, .active, .focused]) | sort'
}

# The rest are the words of a switch that has to be refused.
expect_refused() {
  local before after reply
  before=$(state)
  if reply=$("$UMBRIEL" msg workspace-switch "$@" 2>&1) || [[ $reply != *"output workspace limit reached"* ]]; then
    echo "switching to $* on a full output answered: $reply"
    exit 1
  fi
  after=$(state)
  if [[ $before != "$after" ]]; then
    echo "the refused switch to $* changed the workspaces:"
    diff <(jq -c '.[]' <<< "$before") <(jq -c '.[]' <<< "$after") || true
    exit 1
  fi
}

outputs() {
  cat <<EOF
[output.HEADLESS-1]
position = [0, 0]
workspaces = $1
[output.HEADLESS-2]
position = [1280, 0]
workspaces = 1
[[workspace]]
name = "homed"
home_output = "HEADLESS-2"
persistent = false
EOF
}

configure "$(outputs 64)" 64
"$UMBRIEL_POINTER_CLIENT" 2560 720 move 640 360 > /dev/null
"$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-1 > /dev/null
expect_refused pulled --create --pull
expect_refused homed --pull

configure "[workspaces]
cross_output_switch = \"pull\"
$(outputs 64)" 64
expect_refused pulled --create

configure "$(outputs 63)" 63
"$UMBRIEL" msg workspace-switch pulled --create --pull > /dev/null
if ! "$UMBRIEL" workspaces --json | jq -e '
  [.[] | select(.name == "pulled") | [.output, .active, .focused]] == [["HEADLESS-1", true, true]]
' > /dev/null; then
  echo "the last free place did not take the pulled workspace: $(state)"
  exit 1
fi

echo "a pull without room changes nothing, and one with room creates the workspace here"
