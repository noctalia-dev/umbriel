#!/usr/bin/env bash
# A cancelled drag puts its window back beside the rows it left even when the layout changed meanwhile: a column
# closing to its left does not send it elsewhere, a window whose column emptied and went comes back as a column of its
# own, and a tab dragged out of its bar rejoins its group.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout.scrolling]
default_extent_fraction = 0.4

[animation]
duration_ms = 1
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn_client() {
  foot --title="$1" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "$1"
}

close_client() {
  kill "$(window_by_title "$1" | jq '.pid')"
  await_window_closed "$1"
}

expect_lifted() {
  "$UMBRIEL" settle
  [[ $(window_by_title "$1" | jq '.column') == -1 ]] || { echo "the drag did not lift '$1'"; exit 1; }
}

mod_drag() {
  "$UMBRIEL" msg window-focus "$(window_by_title "$1" | jq -r '.id')" > /dev/null
  "$UMBRIEL" settle
  read -r x y <<< "$(window_by_title "$1" | jq -r '"\(.x + .w / 2 | floor) \(.y + 60)"')"
  pointer_hold 1280 720 mod logo move "$x" "$y" press "$BTN_LEFT" move "$((x + 40))" "$((y + 40))" \
    -- release "$BTN_LEFT" mod none
  expect_lifted "$1"
}

cancel_with_overview() {
  "$UMBRIEL" msg overview-open > /dev/null
  "$UMBRIEL" settle
  "$UMBRIEL" msg overview-close > /dev/null
  pointer_release
  "$UMBRIEL" settle
}

rows() { "$UMBRIEL" windows --json | jq -c 'map(select(.title == "top" or .title == "bottom")) | sort_by(.title) | map({title, row, h})'; }

spawn_client left
spawn_client top
spawn_client bottom
"$UMBRIEL" msg window-consume-left > /dev/null
"$UMBRIEL" msg window-modify-height-up 0.2 > /dev/null
spawn_client other
"$UMBRIEL" settle
before=$(rows)

mod_drag bottom
close_client left
cancel_with_overview
after=$(rows)
if [[ $after != "$before" ]] || ! "$UMBRIEL" windows --json | jq -e 'map(select(.title == "top" or .title == "bottom") | .column) == [0, 0]' > /dev/null; then
  echo "expected 'bottom' back under 'top' as before ($before): $("$UMBRIEL" windows --json)"
  exit 1
fi

mod_drag bottom
close_client top
cancel_with_overview
if ! "$UMBRIEL" windows --json | jq -e '
  (.[] | select(.title == "bottom")) as $bottom | (.[] | select(.title == "other")) as $other
  | $bottom.column == 0 and $bottom.row == 0 and $other.column == 1
' > /dev/null; then
  echo "expected 'bottom' back as a column of its own before 'other': $("$UMBRIEL" windows --json)"
  exit 1
fi

close_client bottom
close_client other
spawn_client tab-a
spawn_client tab-b
"$UMBRIEL" msg window-consume-left > /dev/null
spawn_client tab-c
"$UMBRIEL" msg window-consume-left > /dev/null
"$UMBRIEL" msg column-toggle-tabbed > /dev/null
"$UMBRIEL" msg column-focus-tab 2 > /dev/null
"$UMBRIEL" settle

# The first tab's slot in the bar just above the shown tab.
read -r x y <<< "$(window_by_title tab-b | jq -r '"\(.x + .w / 6 | floor) \(.y - 12)"')"
pointer_hold 1280 720 move "$x" "$y" press "$BTN_LEFT" move "$((x + 40))" "$((y + 80))" move "$((x + 60))" "$((y + 160))" \
  -- release "$BTN_LEFT"
expect_lifted tab-a
cancel_with_overview
if ! "$UMBRIEL" windows --json | jq -e '
  map(select(.title | startswith("tab-"))) | sort_by(.title)
  | map(.column) == [0, 0, 0] and map(.row) == [0, 1, 2] and all(.tabbed)
' > /dev/null; then
  echo "expected tab-a back as the first tab of its group: $("$UMBRIEL" windows --json)"
  exit 1
fi

echo "cancelled drags put their windows back"
