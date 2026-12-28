#!/usr/bin/env bash
# harness: xcursor-theme=true
# An overview card's close button behaves like a title-bar close button: the pointing cursor over it, a hover tint, and
# a click that closes the window. `close_buttons = false` removes it.
set -euo pipefail

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/card-close.png"

# Give the pointing cursor a distinct size so the renderer identifies it without a host theme (as
# input/title_bar_button_hover does).
python3 - "$XCURSOR_PATH" "$XCURSOR_THEME" <<'PY'
from pathlib import Path
import shutil, struct, sys
root = Path(sys.argv[1])
target = root / 'card-close' / 'cursors'
target.mkdir(parents=True)
shutil.copyfile(root / sys.argv[2] / 'cursors/default', target / 'default')
chunk = struct.pack('<9I', 36, 0xFFFD0002, 24, 1, 7, 7, 0, 0, 0) + struct.pack('<I', 0xFF00FF00) * 49
(target / 'pointer').write_bytes(struct.pack('<4I', 0x72756358, 16, 0x00010000, 1) + struct.pack('<3I', 0xFFFD0002, 24, 28) + chunk)
resize = struct.pack('<9I', 36, 0xFFFD0002, 24, 1, 11, 11, 0, 0, 0) + struct.pack('<I', 0xFFFF0000) * 121
resize_bytes = struct.pack('<4I', 0x72756358, 16, 0x00010000, 1) + struct.pack('<3I', 0xFFFD0002, 24, 28) + resize
for name in ('e-resize', 'w-resize', 'n-resize', 's-resize', 'ne-resize', 'nw-resize', 'se-resize', 'sw-resize', 'right_side'):
    (target / name).write_bytes(resize_bytes)
PY
sed -i 's/^theme = .*/theme = "card-close"/' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'EOF'
[animation]
enabled = false
[appearance]
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false
[appearance.title_bar]
button_glyph = "always"
[colors.title_bar]
background = "#000000FF"
close = "#C0C000FF"
[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"
[overview]
titles = false
[input]
tiled_edge_resize = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" card-close 600 400 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 1 ]] && break
  sleep 0.1
done
"$UMBRIEL" settle
read -r wx wy ww wh < <("$UMBRIEL" windows --json | jq -r '.[0] | "\(.x) \(.y) \(.w) \(.h)"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$((wx + ww))" "$((wy + wh / 2))"
"$UMBRIEL" settle
if [[ $("$UMBRIEL" cursor-state --json | jq -r '.image.texture_width') != 11 ]]; then
  echo "tiled_edge_resize did not show resize cursor before overview: $("$UMBRIEL" cursor-state --json)"
  exit 1
fi
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
if [[ $("$UMBRIEL" cursor-state --json | jq -r '.image.texture_width') == 11 ]]; then
  echo "resize cursor leaked immediately on overview-open: $("$UMBRIEL" cursor-state --json)"
  exit 1
fi
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$((wx + ww - 20))" "$((wy + wh / 2 - 20))"
"$UMBRIEL" settle
if [[ $("$UMBRIEL" cursor-state --json | jq -r '.image.texture_width') == 11 ]]; then
  echo "resize cursor leaked into overview after motion: $("$UMBRIEL" cursor-state --json)"
  exit 1
fi

button_box() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'r > 0.6 && g > 0.6 && b < 0.2'
}
cursor_size() {
  "$UMBRIEL" cursor-state --json | jq -r '.image.texture_width'
}

read -r bx by bw bh < <(button_box)
if ((bw == 0 || bh == 0)); then
  echo "no close button on the card"
  exit 1
fi
cx=$((bx + bw / 2)) cy=$((by + bh / 2))
idle=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$((bx + 1))" "$cy" | awk '{print $1}')

"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$cx" "$cy"
"$UMBRIEL" settle
if [[ $(cursor_size) != 7 ]]; then
  echo "the cursor over the close button is not the pointing cursor: $("$UMBRIEL" cursor-state --json)"
  exit 1
fi
grim "$IMAGE"
hovered=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$((bx + 1))" "$cy" | awk '{print $1}')
if ((hovered < idle + 10)); then
  echo "the hovered close button did not lighten: $idle to $hovered"
  exit 1
fi

"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$((bx - 60))" "$((cy + 60))"
"$UMBRIEL" settle
if [[ $(cursor_size) == 7 ]]; then
  echo "the pointing cursor stayed after leaving the close button"
  exit 1
fi

"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$cx" "$cy" click 272
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 0 ]] && break
  sleep 0.1
done
if [[ $("$UMBRIEL" windows --json | jq 'length') -ne 0 ]]; then
  echo "clicking the close button did not close the window"
  exit 1
fi

# Without close buttons the card shows none.
FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" card-close 600 400 > "$UMBRIEL_RUNTIME_DIR/client2.log" 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 1 ]] && break
  sleep 0.1
done
sed -i 's/^titles = false$/titles = false\nclose_buttons = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
read -r _ _ bw _ < <(button_box)
if ((bw != 0)); then
  echo "close_buttons = false still drew a close button"
  exit 1
fi

echo "card close buttons show the pointing cursor and hover tint, close only their window, and can be turned off"
