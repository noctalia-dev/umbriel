#!/usr/bin/env bash
# A float moved to the top edge keeps its title bar and border on the output.
set -euo pipefail

readonly TITLE_BAR=28
readonly BORDER=2

cat >> "$UMBRIEL_CONFIG" << EOF

[layout]
gap = 0

[appearance]
border_width = $BORDER
outer_border_width = 0

[appearance.title_bar]
mode = "on"
height = $TITLE_BAR
EOF
"$UMBRIEL" msg config-reload > /dev/null

foot --title=float sh -c 'sleep 120' > /dev/null 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') == 1 ]] && break
  sleep 0.1
done
"$UMBRIEL" msg window-toggle-floating > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg window-move-up > /dev/null
"$UMBRIEL" settle

y=$("$UMBRIEL" windows --json | jq '.[0].y')
if ((y != TITLE_BAR + BORDER)); then
  echo "expected the client top at $((TITLE_BAR + BORDER)) below its title bar and border, got y=$y"
  exit 1
fi

echo "a float moved to the top edge kept its title bar on the output"
