#!/usr/bin/env bash
# harness: outputs=3
# A backend that refuses an output-management request halfway leaves every output as it was
set -euo pipefail

# shellcheck source=tests/harness/lib.sh
source "$UMBRIEL_HARNESS_LIB"

readonly MANAGEMENT=$UMBRIEL_OUTPUT_MANAGEMENT_CLIENT

fail() {
  echo "$1"
  exit 1
}

# Everything a request may change, plus where the windows are.
desktop() {
  "$UMBRIEL" settle > /dev/null
  "$UMBRIEL" outputs --json | jq -S 'walk(if type == "object" then del(.commits, .commit_seq) else . end)'
  "$UMBRIEL" windows --json | jq -S 'sort_by(.title)'
}

output_field() {
  "$UMBRIEL" outputs --json | jq -r --arg name "$1" '.[] | select(.name == $name) | '"$2"
}

# HEADLESS-2 stays off the desktop until the request that must fail, so its remembered mode has to come back too.
"$MANAGEMENT" apply enable HEADLESS-2 mode HEADLESS-2 1000x700 > /dev/null
"$MANAGEMENT" apply disable HEADLESS-2 > /dev/null
[[ $(output_field HEADLESS-2 .enabled) == false ]] || fail "HEADLESS-2 was not disabled"

foot --title=first sleep 120 > /dev/null 2>&1 &
await_window first > /dev/null
"$UMBRIEL" msg output-focus-next > /dev/null
foot --title=third sleep 120 > /dev/null 2>&1 &
await_window third > /dev/null

before=$(desktop)
jq -e -s '.[1] | map(.output) | sort == ["HEADLESS-1", "HEADLESS-3"]' <<< "$before" > /dev/null \
  || fail "the windows opened on the wrong outputs: $before"

request() {
  "$MANAGEMENT" apply enable HEADLESS-2 mode HEADLESS-1 800x600 mode HEADLESS-2 640x480 mode HEADLESS-3 1024x768
}

# How many commits HEADLESS-1 and HEADLESS-3 refuse, and what the compositor then says about the recovery. One head
# refuses the request, and the grouped rollback works. Then the other refuses the rollback, which leaves it changed until
# it is restored alone. Last, one head refuses even that.
for step in "0 1 " \
  "1 1 restored a partial output-management commit one output at a time" \
  "0 3 failed to restore all outputs after a partial output-management commit"; do
  read -r first third message <<< "$step"
  logged=$(wc -l < "$UMBRIEL_LOG")
  "$UMBRIEL" output-commit-fail HEADLESS-1 "$first" > /dev/null
  "$UMBRIEL" output-commit-fail HEADLESS-3 "$third" > /dev/null
  if request > /dev/null 2>&1; then
    fail "a refused request ($first $third) was reported as applied"
  fi
  after=$(desktop)
  [[ $after == "$before" ]] \
    || fail "refusals $first $third did not leave the desktop alone: $(diff <(echo "$before") <(echo "$after"))"
  recovery=$(tail -n +$((logged + 1)) "$UMBRIEL_LOG" | grep -E 'partial output-management commit' || true)
  if [[ -z $message ]]; then
    [[ -z $recovery ]] || fail "the grouped rollback did not suffice: $recovery"
  else
    [[ $recovery == *"$message"* ]] || fail "refusals $first $third: expected '$message', got '$recovery'"
  fi
done

# Nothing of the refused requests lingers.
request > /dev/null
[[ $(output_field HEADLESS-2 .enabled) == true ]] || fail "the accepted request did not enable HEADLESS-2"
[[ $(output_field HEADLESS-1 .logical_size.width) == 800 ]] || fail "the accepted request did not resize HEADLESS-1"

echo "refused output-management requests restored modes, layout, windows and the disabled output"
