#!/usr/bin/env bash
# harness: outputs=1
# A window card only becomes a drag after 20 logical pixels of pointer travel. Below the threshold a press and release
# stays a click that closes the overview onto the card; at the threshold the card drags and a release over its own
# workspace keeps the overview open.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly EVENTS="$UMBRIEL_RUNTIME_DIR/overview-events.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[overview]
zoom = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null

pointer() {
  "$UMBRIEL_POINTER_CLIENT" 1280 720 "$@"
}

"$UMBRIEL" subscribe overview > "$EVENTS" &
state() { jq -s -r 'map(select(.event == "overview")) | last | "\(.data.open) \(.data.mode)"' "$EVENTS"; }

FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" threshold 1200 700 > "$UMBRIEL_RUNTIME_DIR/threshold.log" 2>&1 &
for _ in $(seq 80); do
  [[ $("$UMBRIEL" windows --json | jq length) -eq 1 ]] && break
  sleep 0.025
done
"$UMBRIEL" settle

# The full-window card previews at half size from 320,180, so its middle is 640,360. A 19 px move stays a click.
pointer move 640 360
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
pointer press "$BTN_LEFT" move 659 360 release "$BTN_LEFT"
"$UMBRIEL" settle
if [[ $(state) != false* ]]; then
  echo "RED: a 19 px move did not stay a click (state: $(state))"
  exit 1
fi

# A 20 px move starts the drag; releasing over the same card keeps the overview open.
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
pointer move 640 360 press "$BTN_LEFT" move 660 360 release "$BTN_LEFT"
"$UMBRIEL" settle
if [[ $(state) != "true workspaces" ]]; then
  echo "RED: a 20 px move did not start a card drag (state: $(state))"
  exit 1
fi
if [[ $("$UMBRIEL" windows --json | jq length) -ne 1 ]]; then
  echo "RED: the threshold drag lost the window: $("$UMBRIEL" windows --json)"
  exit 1
fi

"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle
echo "GREEN: 19 px closed the overview onto the card, while 20 px started a drag that kept it open"
