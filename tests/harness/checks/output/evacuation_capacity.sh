#!/usr/bin/env bash
# harness: outputs=2
# At the workspace limit, another lost output uses a native fallback even when
# the active workspace is already a refuge, preserving its existing tiles.
set -euo pipefail

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[output.HEADLESS-1]
workspaces = 63

[output.HEADLESS-2]
workspaces = 1

[output.HEADLESS-3]
workspaces = 1
EOF
"$UMBRIEL" msg config-reload > /dev/null

field() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg field "$2" \
    '.[] | select(.title == $title) | .[$field]'
}

spawn() {
  local title=$1 selector=$2 count=$3 id
  local -a words
  read -ra words <<< "$selector"
  "$UMBRIEL" msg workspace-switch "${words[@]}" > /dev/null
  "$UMBRIEL_UNMAP_CLIENT" "$title" 800 600 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  for _ in $(seq 50); do
    [[ $("$UMBRIEL" windows --json | jq 'length') == "$count" ]] && break
    sleep 0.1
  done
  id=$(field "$title" id)
  if [[ -z $id ]]; then
    echo "window '$title' did not map: $(< "$UMBRIEL_RUNTIME_DIR/$title.log")"
    return 1
  fi
  "$UMBRIEL" msg window-focus "$id" > /dev/null
  "$UMBRIEL" msg window-move-to-workspace "${words[@]}" > /dev/null
}

spawn local '--index 1 --output HEADLESS-1' 1
readonly LOCAL_HOME="$(field local workspace)"
spawn first-left '--index 1 --output HEADLESS-2' 2
spawn first-right '--index 1 --output HEADLESS-2' 3
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
"$UMBRIEL" settle
readonly FIRST_REFUGE="$(field first-left workspace)"
workspaces=$("$UMBRIEL" workspaces --json)
if [[ $FIRST_REFUGE == "$LOCAL_HOME" || $(field first-right workspace) != "$FIRST_REFUGE" ]] || \
    ! jq -e --arg refuge "$FIRST_REFUGE" '
      length == 64 and any(.[]; .id == $refuge and .index == 64 and .named == false and .window_count == 2)
    ' <<< "$workspaces" > /dev/null; then
  summary=$(jq -c '{count:length, occupied:[.[] | select(.occupied)]}' <<< "$workspaces")
  echo "first lost output did not receive a separate temporary workspace at position 64: $("$UMBRIEL" windows --json) $summary"
  exit 1
fi
"$UMBRIEL" msg workspace-switch --index 64 --output HEADLESS-1 > /dev/null
"$UMBRIEL" settle
readonly FIRST_LAYOUT="$("$UMBRIEL" windows --json | jq -c '
  [.[] | select(.title | startswith("first-")) | {title, column, row, x, y, w, h}] | sort_by(.title)
')"
"$UMBRIEL" output-create HEADLESS-3 > /dev/null
spawn second '--index 1 --output HEADLESS-3' 4
"$UMBRIEL" msg workspace-switch --index 64 --output HEADLESS-1 > /dev/null
"$UMBRIEL" output-destroy HEADLESS-3 > /dev/null
"$UMBRIEL" settle
windows=$("$UMBRIEL" windows --json)
if ! jq -e --arg refuge "$FIRST_REFUGE" '
  length == 4 and all(.[]; .column >= 0) and
  all(.[] | select(.title | startswith("first-")); .workspace == $refuge) and
  any(.[]; .title == "second" and .workspace != $refuge and .output == "HEADLESS-1")
' <<< "$windows" > /dev/null; then
  echo "capacity fallback removed a preexisting refugee from its layout: $windows"
  exit 1
fi
actual=$(jq -c '
  [.[] | select(.title | startswith("first-")) | {title, column, row, x, y, w, h}] | sort_by(.title)
' <<< "$windows")
if [[ $actual != "$FIRST_LAYOUT" ]]; then
  echo "capacity fallback changed the occupied refuge layout: expected $FIRST_LAYOUT, got $actual"
  exit 1
fi
workspaces=$("$UMBRIEL" workspaces --json)
if [[ $(jq 'length' <<< "$workspaces") != 64 ]]; then
  echo "capacity fallback exceeded the workspace limit: $workspaces"
  exit 1
fi

# A persistent named workspace detaches when every remaining output is at the 64-workspace limit; restoring a
# scratchpad whose return workspace was that detached name must fall back cleanly instead of dereferencing null.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output.HEADLESS-4]
workspaces = ["pad-origin"]
EOF
"$UMBRIEL" output-create HEADLESS-4 > /dev/null
"$UMBRIEL" msg config-reload > /dev/null
spawn pad-window 'pad-origin' 5
readonly PAD_ORIGIN="$(field pad-window workspace)"
"$UMBRIEL" msg window-focus "$(field pad-window id)" > /dev/null
"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" output-destroy HEADLESS-4 > /dev/null
"$UMBRIEL" settle
# The parked workspace is still itself, on no output, and the full output took no 65th.
pad_origin_stays_parked() {
  "$UMBRIEL" workspaces --json | jq -e --arg id "$PAD_ORIGIN" '
    [.[] | select(.name == "pad-origin")] == [.[] | select(.id == $id and .output == null)] and
    any(.[]; .id == $id) and ([.[] | select(.output == "HEADLESS-1")] | length) == 64
  ' > /dev/null && return 0
  echo "pad-origin $1: $("$UMBRIEL" workspaces --json | jq -c '[.[] | select(.occupied or .named)]')"
  return 1
}
pad_origin_stays_parked "did not detach whole when HEADLESS-1 was at capacity"
# Asking for it by name asks the full output to take it in.
if reply=$("$UMBRIEL" msg workspace-switch pad-origin 2>&1) || [[ $reply != *"output workspace limit reached"* ]]; then
  echo "switching to a parked workspace was not refused by the full output: $reply"
  exit 1
fi
pad_origin_stays_parked "did not survive a refused adoption"
"$UMBRIEL" msg window-focus "$(field pad-window id)" > /dev/null
"$UMBRIEL" msg window-restore-from-scratchpad > /dev/null
"$UMBRIEL" settle
if ! "$UMBRIEL" windows --json | jq -e '
  any(.[]; .title == "pad-window" and .output == "HEADLESS-1" and .scratchpad == "" and .workspace != "")
' > /dev/null; then
  echo "scratchpad restore from a detached named workspace did not land on HEADLESS-1: $("$UMBRIEL" windows --json)"
  exit 1
fi
pad_origin_stays_parked "was lost or adopted by the full output"
echo "full inventories preserved tiled membership and safely restored scratchpads from detached named workspaces"
