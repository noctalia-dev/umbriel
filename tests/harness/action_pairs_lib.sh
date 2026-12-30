# Compares each half of an action pair with the exact state it leads to from a common start. Handlers that traded places
# still parse, dispatch and undo each other, so counting actions or running a pair back and forth would not notice.
readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

run() {
  local out
  if ! out=$("$UMBRIEL" msg "$@" 2>&1); then
    echo "'$*' failed: $out"
    exit 1
  fi
  "$UMBRIEL" settle > /dev/null
}

windows() { "$UMBRIEL" windows --json | jq -r "$@"; }
id_of() { windows --arg title "$1" '.[] | select(.title == $title) | .id'; }
focus() { run window-focus "$(id_of "$1")"; }
focused_window() { windows '.[] | select(.active) | .title'; }

expect() {
  local probe=$1 want=$2 context=$3 got
  got=$($probe)
  if [[ $got != "$want" ]]; then
    echo "$context: expected $probe to be '$want', got '$got'"
    exit 1
  fi
}

# reaches <probe> <action> <state> <command>...: runs the action, compares the probe with <state>, and runs the command,
# which must bring the start back.
reaches() {
  local probe=$1 action=$2 want=$3 start
  shift 3
  start=$($probe)
  if [[ $start == "$want" ]]; then
    echo "$action: $probe already is '$want'"
    exit 1
  fi
  run "$action"
  expect "$probe" "$want" "$action"
  "$@"
  expect "$probe" "$start" "putting back what $action did"
}

# Opens windows that take the size they are given, and waits for each in turn.
spawn() {
  local title
  for title in "$@"; do
    FOLLOW_CONFIGURES=1 "$CLIENT" "$title" 300 200 > /dev/null 2>&1 &
    for _ in $(seq 200); do
      [[ -n $(id_of "$title") ]] && break
      sleep 0.02
    done
    "$UMBRIEL" settle > /dev/null
  done
}
