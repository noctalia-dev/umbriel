#!/usr/bin/env bash
# A reflow trails and settles with on_moves, and stays rigid without it; a
# resize trails with on_resize; an opening window stays rigid. Slow sheet
# tuning keeps a fed sheet visibly deforming after the move itself has
# finished, so a pixel change across a frozen-clock advance proves the sheet
# engaged.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
source "$UMBRIEL_REPO/tests/harness/drag_settle_lib.sh"

cat >> "$UMBRIEL_CONFIG" <<'EOF'


[animation]
duration_ms = 600
curve = "linear"
[animation.windows_in]
enabled = true
duration_ms = 600
curve = "linear"
style = "popin"
[animation.windows_move]
enabled = true
duration_ms = 600
curve = "linear"
[animation.windows_resize]
enabled = true
duration_ms = 600
curve = "linear"
[animation.windows_drag]
physics = true
on_moves = true
on_resize = true
stiffness = 1.0
damping = 1.0
max_displacement_px = 200

[[window_rule]]
match.title = "^sheet-move$"
default_floating = false

[[window_rule]]
match.title = "^sheet-resize$"
default_floating = true
default_floating_size_px = { width = 640, height = 360 }
default_position = { x = 320, y = 180, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Pixel-change probe over the whole output: a static, rigid window changes
# nothing between two frozen-clock shots.
deforming() { # $1 label, $2 expected (yes|no)
  local before="$UMBRIEL_RUNTIME_DIR/sheet-$1-before.png" changed
  settle_shot; cp "$SETTLE_IMAGE" "$before"
  "$UMBRIEL" clock-advance 200 > /dev/null
  settle_shot
  read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$before" diff "$SETTLE_IMAGE" "$SETTLE_REGION")
  if [[ $2 == yes && $changed -eq 0 ]]; then
    echo "$1: sheet did not deform (no pixel moved in 200 ms)"; exit 1
  fi
  if [[ $2 == no && $changed -gt 10 ]]; then
    echo "$1: window deformed when it should stay rigid ($changed pixels moved)"; exit 1
  fi
}

# After a sheet has engaged, keep advancing the clock until the pixels stop
# changing; the sheet must settle within a bounded number of advances.
settle_sheet() { # $1 label
  local before="$UMBRIEL_RUNTIME_DIR/sheet-$1-settle.png" changed
  for _ in $(seq 100); do
    settle_shot; cp "$SETTLE_IMAGE" "$before"
    "$UMBRIEL" clock-advance 200 > /dev/null
    settle_shot
    read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$before" diff "$SETTLE_IMAGE" "$SETTLE_REGION")
    ((changed <= 10)) && return 0
  done
  echo "$1: sheet did not settle within 100 advances of 200 ms"; exit 1
}

"$UMBRIEL" clock-freeze
FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" sheet-move 400 300 > "$UMBRIEL_RUNTIME_DIR/sheet-move.log" 2>&1 &
await_window sheet-move
# The opener's own inset must not feed the sheet: once it lands, it is rigid.
"$UMBRIEL" clock-advance 1200 > /dev/null
deforming opening no

# A second window reflows the first: with on_moves the sheet trails and is
# still deforming once the move itself has finished.
FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" sheet-move-2 400 300 > "$UMBRIEL_RUNTIME_DIR/sheet-move-2.log" 2>&1 &
await_window sheet-move-2
"$UMBRIEL" clock-advance 1200 > /dev/null
deforming reflow yes
settle_sheet reflow

# Without on_moves the same reflow (a third window) stays rigid.
sed -i 's/^on_moves = true$/on_moves = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
# Let the earlier sheet finish settling before probing rigidity.
for _ in $(seq 40); do
  before="$UMBRIEL_RUNTIME_DIR/sheet-quiet.png"; settle_shot; cp "$SETTLE_IMAGE" "$before"
  "$UMBRIEL" clock-advance 200 > /dev/null; settle_shot
  read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$before" diff "$SETTLE_IMAGE" "$SETTLE_REGION")
  ((changed == 0)) && break
done
FILL_COLOR=0xFFFFFF00 "$UMBRIEL_UNMAP_CLIENT" sheet-move-3 400 300 > "$UMBRIEL_RUNTIME_DIR/sheet-move-3.log" 2>&1 &
await_window sheet-move-3
"$UMBRIEL" clock-advance 1200 > /dev/null
await_window sheet-move-3
"$UMBRIEL" clock-advance 1200 > /dev/null
deforming reflow-rigid no

# A floating resize trails with on_resize, and stays rigid without it.
FILL_COLOR=0xFF00FFFF "$UMBRIEL_UNMAP_CLIENT" sheet-resize 640 360 > "$UMBRIEL_RUNTIME_DIR/sheet-resize.log" 2>&1 &
await_window sheet-resize
"$UMBRIEL" clock-advance 1200 > /dev/null
await_window sheet-resize
"$UMBRIEL" clock-advance 1200 > /dev/null
"$UMBRIEL" msg window-set-primary-extent 0.25 > /dev/null
"$UMBRIEL" clock-advance 1200 > /dev/null
deforming resize yes
settle_sheet resize
sed -i 's/^on_resize = true$/on_resize = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
for _ in $(seq 40); do
  before="$UMBRIEL_RUNTIME_DIR/sheet-quiet.png"; settle_shot; cp "$SETTLE_IMAGE" "$before"
  "$UMBRIEL" clock-advance 200 > /dev/null; settle_shot
  read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$before" diff "$SETTLE_IMAGE" "$SETTLE_REGION")
  ((changed == 0)) && break
done
"$UMBRIEL" msg window-set-primary-extent 0.5 > /dev/null
"$UMBRIEL" clock-advance 1200 > /dev/null
deforming resize-rigid no
"$UMBRIEL" clock-resume

echo "reflow trails with on_moves, stays rigid without it, resize trails with on_resize, and opening stays rigid"
