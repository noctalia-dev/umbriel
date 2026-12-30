#!/usr/bin/env bash
# harness: outputs=2
# A workspace kept out of sight for a pending launch takes a place on its output. An output whose last place is held that
# way refuses a workspace that lost its own output, which stays parked as it is until the place is free.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
msg() { "$UMBRIEL" msg "$@" > /dev/null; }

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[output.HEADLESS-1]
min_workspaces = 63

[output.HEADLESS-2]
workspaces = ["away"]
EOF
msg config-reload
"$UMBRIEL" settle

workspaces() { "$UMBRIEL" workspaces --json; }

fail() {
  echo "$1: $(workspaces | jq -c '{count: length, shown: [.[] | select(.occupied or .named or .active)]}')"
  exit 1
}

# `away` is on output $1 with its first identity, beside $2 workspaces on HEADLESS-1.
expect() {
  "$UMBRIEL" settle
  workspaces | jq -e --arg id "$AWAY" --argjson output "$1" --argjson count "$2" '
    [.[] | select(.name == "away") | [.id, .output]] == [[$id, $output]] and
    ([.[] | select(.output == "HEADLESS-1")] | length) == $count
  ' > /dev/null || fail "$3"
}

AWAY=$(workspaces | jq -r '.[] | select(.name == "away") | .id')
readonly AWAY

# A launch from the workspace before the empty last one waits at the gate.
msg workspace-switch --index 62 --output HEADLESS-1
"$UMBRIEL" settle
"$UMBRIEL_UNMAP_CLIENT" source > "$UMBRIEL_RUNTIME_DIR/source.log" 2>&1 &
await_window source
SOURCE=$(window_by_title source | jq -r .workspace)
readonly SOURCE GATE="$UMBRIEL_RUNTIME_DIR/gate" READY="$UMBRIEL_RUNTIME_DIR/ready"
mkfifo "$GATE"
exec {gate_fd}<> "$GATE"
msg spawn "printf 'ready\\n' > '$READY'; read -r _ < '$GATE'; exec '$UMBRIEL_UNMAP_CLIENT' late > '$UMBRIEL_RUNTIME_DIR/late.log' 2>&1"
await_lines "$READY" 'ready$' 1

# Emptied and left, it goes out of sight once the last one fills and needs an empty one after it: 63 on show and one
# reserved.
msg window-close "$(window_by_title source | jq -r .id)"
await_lines "$UMBRIEL_RUNTIME_DIR/source.log" 'unmapped$' 1
msg workspace-switch --index 63 --output HEADLESS-1
"$UMBRIEL" settle
"$UMBRIEL_UNMAP_CLIENT" filler > "$UMBRIEL_RUNTIME_DIR/filler.log" 2>&1 &
await_window filler
expect '"HEADLESS-2"' 63 "the launch destination was not put aside"
if workspaces | jq -e --arg id "$SOURCE" 'any(.[]; .id == $id)' > /dev/null; then
  fail "the launch destination is still on show"
fi

"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
expect null 63 "the reserved place did not count when a workspace looked for an output"

if reply=$("$UMBRIEL" msg workspace-switch away 2>&1) || [[ $reply != *"output workspace limit reached"* ]]; then
  fail "the output took in a workspace over its reserved place: $reply"
fi
expect null 63 "the refused workspace did not stay parked as it was"

# The launch claims its place, which leaves one empty workspace too many. That one goes, and the parked one moves in.
printf 'start\n' >&"$gate_fd"
await_window late
"$UMBRIEL" settle
if [[ $(window_by_title late | jq -r .workspace) != "$SOURCE" ]]; then
  fail "the late launch lost its reserved workspace $SOURCE"
fi
workspaces | jq -e --arg id "$AWAY" '
  length <= 64 and [.[] | select(.name == "away") | [.id, .output]] == [[$id, "HEADLESS-1"]]
' > /dev/null || fail "the parked workspace did not move in once there was room"

echo "a reserved launch destination kept its place, and the parked workspace kept its identity until there was room"
