#!/usr/bin/env bash
# harness: outputs=1
# umbriel_shell_material_v1: requests wait for the commit and are ignored outside their ranges, a panel joins its host
# only while no surface that has not cleared its material is stacked between them, touching bodies and the output frame
# share one outline, the frame reserves its thickness, and every backing goes away with its material, its surface or its
# client.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly LOG="$UMBRIEL_RUNTIME_DIR/material.log"
readonly FIFO="$UMBRIEL_RUNTIME_DIR/material.fifo"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/material.png"
readonly BLACK='0 0 0' RED='255 0 0' WHITE='255 255 255'
# Opaque red, white 2px border, no shadow, no blur.
readonly STYLE='FF0000FF FFFFFFFF 2 0 0'
readonly OUT=HEADLESS-1

cat >> "$UMBRIEL_CONFIG" <<'EOF_CONFIG'

[output.HEADLESS-1]
mode = "1280x720"

[colors]
backdrop = "#000000FF"

[animation]
enabled = false
EOF_CONFIG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$FIFO"
"$UMBRIEL_SHELL_MATERIAL_CLIENT" < "$FIFO" > "$LOG" 2>&1 &
client_pid=$!
exec {client}> "$FIFO"

# Sends the commands on stdin, then captures the settled frame.
step=
frame() {
  step=$1
  cat >&"$client"
  echo "sync $step" >&"$client"
  await_events "$LOG" "done $step" 1 "the material client"
  "$UMBRIEL" settle > /dev/null
  grim "$IMAGE"
}

expect() {
  local x=$1 y=$2 wanted=$3 got
  got=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$x" "$y")
  if [[ $got != "$wanted" ]]; then
    echo "$step: expected $wanted at $x,$y, got $got"
    exit 1
  fi
}

expect_usable() {
  local got
  got=$("$UMBRIEL" outputs --json | jq -r '.[0].usable_area | "\(.x),\(.y) \(.width)x\(.height)"')
  if [[ $got != "$1" ]]; then
    echo "$step: expected the usable area $1, got $got"
    exit 1
  fi
}

# A 40px bar along the top, joined by a panel that hangs 100px below it.
frame uncommitted << EOF_COMMANDS
surface bar $OUT 2 13 0 0 0 60
set_bar bar 0 0 0 1280 40 0 0 0 0 0 $STYLE
EOF_COMMANDS
expect 640 20 "$BLACK"
frame bar <<< 'commit bar'
expect 640 20 "$RED"
expect 640 38 "$WHITE"
expect 640 50 "$BLACK"

frame out-of-range << EOF_COMMANDS
set_bar bar 4 0 0 1280 60 0 0 0 0 0 $STYLE
set_bar bar -1 0 0 1280 60 0 0 0 0 0 $STYLE
set_bar bar 0 0 0 0 60 0 0 0 0 0 $STYLE
set_bar bar 0 0 0 1280 60 0 0 0 0 -1 $STYLE
set_bar bar 0 0 0 1280 60 0 0 0 0 0 FF0000FF FFFFFFFF -1 0 0
set_bar bar 0 0 0 1280 60 0 0 0 0 0 FF0000FF FFFFFFFF 2 1.5 0
set_bar bar 0 0 0 1280 60 0 0 0 0 0 FF0000FF FFFFFFFF 2 0 2
set_bar_body bar 0 0 0 1280 60 -1 0 0 0 1 $STYLE
set_bar_body bar 0 0 0 1280 60 0 0 0 0 2 $STYLE
set_detached bar 0 0 0 1280 60 -1 $STYLE 1
set_detached bar 0 0 0 1280 60 0 $STYLE 1.5
set_frame bar 0 0 $STYLE
set_frame bar 33 0 $STYLE
set_frame bar 8 -1 $STYLE
set_popup_shadow bar 0 2
set_panel bar bar 0 0 100 100 0 50
commit bar
EOF_COMMANDS
expect 640 38 "$WHITE"
expect 640 50 "$BLACK"
expect_usable '0,0 1280x720'

frame joined << EOF_COMMANDS
surface panel $OUT 2 5 40 200 300 200
set_panel panel bar 0 0 300 200 0 100
commit panel
EOF_COMMANDS
expect 350 39 "$RED"
expect 350 100 "$RED"
expect 350 138 "$WHITE"
expect 350 145 "$BLACK"
expect 640 38 "$WHITE"

frame deeper-than-the-panel << EOF_COMMANDS
set_panel panel bar 0 0 300 200 0 201
commit panel
EOF_COMMANDS
expect 350 138 "$WHITE"

# A surface between the two keeps the bar's edge drawn across the panel.
frame obstructed << EOF_COMMANDS
destroy panel
surface between $OUT 2 5 60 300 20 20
surface panel $OUT 2 5 40 200 300 200
set_panel panel bar 0 0 300 200 0 100
commit panel
EOF_COMMANDS
expect 350 38 "$WHITE"
expect 350 100 "$RED"
frame cleared-between << EOF_COMMANDS
clear between
commit between
EOF_COMMANDS
expect 350 38 "$RED"
expect 350 100 "$RED"
frame released-between << EOF_COMMANDS
release between
commit between
EOF_COMMANDS
expect 350 38 "$WHITE"
frame unobstructed <<< 'destroy between'
expect 350 38 "$RED"
expect 350 100 "$RED"

# The panel keeps an independent backing without its host, and a new bar at the same place is not that host.
frame host-destroyed <<< 'destroy bar'
expect 640 20 "$BLACK"
expect 350 100 "$RED"
frame replacement-host << EOF_COMMANDS
surface bar $OUT 2 13 0 0 0 60
set_bar bar 0 0 0 1280 40 0 0 0 0 0 $STYLE
commit bar
EOF_COMMANDS
expect 350 38 "$WHITE"

frame released << 'EOF_COMMANDS'
release panel
commit panel
clear bar
commit bar
EOF_COMMANDS
expect 350 100 "$BLACK"
expect 640 20 "$BLACK"

frame detached << EOF_COMMANDS
set_detached panel 0 10 10 100 50 0 $STYLE 1
commit panel
EOF_COMMANDS
expect 209 60 "$BLACK"
expect 211 60 "$WHITE"
expect 260 75 "$RED"
frame unmapped <<< 'unmap panel'
expect 260 75 "$BLACK"

# The frame takes its thickness from the usable area. A second, thinner one does not.
frame frame << EOF_COMMANDS
destroy panel
destroy bar
surface ring $OUT 1 5 0 0 10 10
set_frame ring 12 0 $STYLE
commit ring
surface thin $OUT 1 5 0 0 10 10
set_frame thin 8 0 $STYLE
commit thin
EOF_COMMANDS
expect 640 4 "$RED"
expect 640 11 "$WHITE"
expect 640 13 "$BLACK"
expect 4 360 "$RED"
expect 1276 360 "$RED"
expect 640 716 "$RED"
expect_usable '12,12 1256x696'

# Bodies that touch the frame and each other have no edge between them.
frame shared-outline << EOF_COMMANDS
surface top $OUT 2 5 12 200 400 40
set_bar_body top 0 0 0 400 40 0 0 0 0 0 $STYLE
commit top
surface side $OUT 2 5 52 300 50 100
set_bar_body side 2 0 0 50 100 0 0 0 0 0 $STYLE
commit side
EOF_COMMANDS
expect 400 11 "$RED"
expect 325 51 "$RED"
expect 400 50 "$WHITE"
expect 325 150 "$WHITE"
expect 700 11 "$WHITE"

frame thinner-frame <<< 'destroy ring'
expect 640 7 "$WHITE"
expect 640 9 "$BLACK"
expect_usable '8,8 1264x704'

exec {client}>&-
wait "$client_pid"
"$UMBRIEL" settle > /dev/null
grim "$IMAGE"
step=disconnected
expect 640 4 "$BLACK"
expect 400 30 "$BLACK"
expect_usable '0,0 1280x720'
echo "shell materials follow commits, join, share outlines, reserve the frame and leave with their surfaces"
