#!/usr/bin/env bash
# A Mod+drag on a dwindle tab carries its whole tile: the group lands as one tile, in its old order, with the same tab shown.
set -euo pipefail

readonly BTN_LEFT=272

spawn_client() {
  foot --title="$1" sh -c 'sleep 120' > /dev/null 2>&1 &
}

wait_for_windows() {
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq 'length') == "$1" ]] && return 0
    sleep 0.1
  done
  echo "expected $1 window(s): $("$UMBRIEL" windows --json)"
  return 1
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "dwindle"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-set-layout dwindle > /dev/null

spawn_client tab-a
wait_for_windows 1
spawn_client tab-b
wait_for_windows 2
"$UMBRIEL" msg column-toggle-tabbed > /dev/null
"$UMBRIEL" msg window-consume-left > /dev/null
spawn_client other
wait_for_windows 3
"$UMBRIEL" settle

windows=$("$UMBRIEL" windows --json)
read -r x y <<< "$(jq -r '.[] | select(.title == "tab-b") | "\(.x + (.w / 2 | floor)) \(.y + (.h / 2 | floor))"' <<< "$windows")"
read -r drop_x drop_y <<< "$(jq -r '.[] | select(.title == "other") | "\(.x + .w - 20) \(.y + (.h / 2 | floor))"' <<< "$windows")"

"$UMBRIEL_POINTER_CLIENT" 1280 720 mod logo move "$x" "$y" press "$BTN_LEFT" move "$((x + 40))" "$y" move "$drop_x" "$drop_y" \
  release "$BTN_LEFT" mod none
"$UMBRIEL" settle

windows=$("$UMBRIEL" windows --json)
if ! jq -e '
  (map(select(.title | startswith("tab-")))) as $tabs
  | (.[] | select(.title == "other")) as $other
  | ($tabs | map(.title) | sort) == ["tab-a", "tab-b"]
    and ($tabs | map(.tab_index) | sort) == [0, 1]
    and ($tabs | map([.x, .y, .w, .h]) | unique | length) == 1
    and ($tabs[0].x != $other.x or $tabs[0].y != $other.y)
    and ($tabs | map(select(.title == "tab-b" and .active and (.tab_hidden | not))) | length) == 1
    and ($tabs | map(select(.title == "tab-a" and .tab_hidden)) | length) == 1
' <<< "$windows" > /dev/null; then
  echo "expected the dwindle tab group to move as one tile, tab-b shown: $windows"
  exit 1
fi

echo "Mod+drag moved the dwindle tab group as one"
