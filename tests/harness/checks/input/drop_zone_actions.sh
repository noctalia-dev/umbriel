#!/usr/bin/env bash
# Every drop zone takes the window it catches: a region, a maximization, or nothing.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"
cat >>"$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
mode = "stacking"
[layout.stacking]
drop_zones = true
[layout.stacking.drop_zone_actions]
top = "maximize"
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.title_bar]
mode = "forced"
[appearance.shadow]
enabled = false
[colors]
insert_hint = "#00FFFFFF"
[[window_rule]]
match.title = "^zone-action$"
default_floating = true
default_position = { x = 173, y = 109, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload >/dev/null
"$UMBRIEL_FRACTIONAL_CLIENT" zone-action 480 300 >"$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
title_bar_wait_box zone-action 480x300+173+109

# Holds the button on the window and drags it to a point.
drag_to() {
    "$UMBRIEL" msg window-clear-region >/dev/null
    "$UMBRIEL" msg window-move-to top_left 173 109 >/dev/null
    title_bar_wait_box zone-action 480x300+173+109
    pointer_hold 1280 720 move 400 240 mod logo press 272 move "$1" "$2" -- release 272 mod none
}

# The insert hint the drag draws, as "x y w h".
wait_preview() {
    local expected=$1 bounds=
    for _ in $(seq 60); do
        grim "$UMBRIEL_RUNTIME_DIR/preview.png"
        bounds=$("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/preview.png" bbox 'r < 0.1 && g > 0.9 && b > 0.9')
        [[ $bounds == "$expected" ]] && break
        sleep 0.025
    done
    [[ $bounds == "$expected" ]] || {
        echo "preview: $bounds, expected $expected"
        exit 1
    }
}

# A maximizing zone previews the whole margin area and maximizes on the drop.
drag_to 640 0
wait_preview "8 8 1264 704"
pointer_release
title_bar_wait_field zone-action maximized true
title_bar_wait_field zone-action maximized_to_edges false
title_bar_wait_field zone-action region null
title_bar_wait_box zone-action 1264x676+8+36
# The restore box is the window's own box from before the drag.
"$UMBRIEL" msg window-toggle-maximize >/dev/null
title_bar_wait_field zone-action maximized false
title_bar_wait_box zone-action 480x300+173+109

# Dragging the maximized window away from the top leaves it at its normal size.
drag_to 640 0
pointer_release
title_bar_wait_field zone-action maximized true
pointer_hold 1280 720 move 400 200 mod logo press 272 move 400 400 -- release 272 mod none
pointer_release
title_bar_wait_field zone-action maximized false
title_bar_wait_field zone-action region null
actual=$(title_bar_window zone-action | jq -r '"\(.w)x\(.h)"')
[[ $actual == "480x300" ]] || {
    echo "dragging the maximized window away left it at $actual, expected 480x300"
    exit 1
}

# An edges zone previews the full usable area and maximizes to the edges on the drop.
sed -i 's/^top = "maximize"$/top = "edges"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
drag_to 640 0
wait_preview "0 0 1280 720"
pointer_release
title_bar_wait_field zone-action maximized true
title_bar_wait_field zone-action maximized_to_edges true
title_bar_wait_field zone-action region null
title_bar_wait_box zone-action 1280x692+0+28
# The restore box is the window's own box from before the drag.
"$UMBRIEL" msg window-toggle-maximize-to-edges >/dev/null
title_bar_wait_field zone-action maximized false
title_bar_wait_field zone-action maximized_to_edges false
title_bar_wait_box zone-action 480x300+173+109

# Dragging the edge-maximized window away from the top leaves it at its normal size.
drag_to 640 0
pointer_release
title_bar_wait_field zone-action maximized_to_edges true
pointer_hold 1280 720 move 400 200 mod logo press 272 move 400 400 -- release 272 mod none
pointer_release
title_bar_wait_field zone-action maximized false
title_bar_wait_field zone-action maximized_to_edges false
title_bar_wait_field zone-action region null
actual=$(title_bar_window zone-action | jq -r '"\(.w)x\(.h)"')
[[ $actual == "480x300" ]] || {
    echo "dragging the edge-maximized window away left it at $actual, expected 480x300"
    exit 1
}

# A side edge can maximize too.
sed -i 's/^top = "edges"$/top = "region"\nleft = "maximize"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
drag_to 0 360
wait_preview "8 8 1264 704"
pointer_release
title_bar_wait_field zone-action maximized true
title_bar_wait_field zone-action region null
"$UMBRIEL" msg window-toggle-maximize >/dev/null
title_bar_wait_field zone-action maximized false

# A closed zone catches nothing: the drop stays a free drop.
sed -i 's/^left = "maximize"$/left = "none"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
drag_to 0 360
pointer_release
title_bar_wait_field zone-action region null
title_bar_wait_field zone-action maximized false

# A closed corner catches nothing either, and does not hand the pointer to the edge.
sed -i 's/^left = "none"$/left = "region"\nbottom_left = "none"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
drag_to 2 719
pointer_release
title_bar_wait_field zone-action region null
title_bar_wait_field zone-action maximized false
# The corner next to it still catches.
drag_to 1279 719
wait_preview "644 364 628 348"
pointer_release
title_bar_wait_field zone-action region bottom_right

# A closed edge leaves the corners along it catching.
sed -i 's/^top = "region"$/top = "none"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
drag_to 50 0
wait_preview "8 8 628 348"
pointer_release
title_bar_wait_field zone-action region top_left

# The default keeps the halves.
sed -i -e 's/^bottom_left = "none"$//' -e 's/^top = "none"$//' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
drag_to 640 0
wait_preview "8 8 1264 348"
pointer_release
title_bar_wait_field zone-action region top
title_bar_wait_field zone-action maximized false
echo "every drop zone takes the window it catches as a region, a maximization, or nothing"
