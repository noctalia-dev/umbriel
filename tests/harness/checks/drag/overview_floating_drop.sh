#!/usr/bin/env bash
# Floating overview drops preserve reachable release positions and clamp far-margin releases into the usable area.
# The desktop window keeps the placement shown by its dropped card.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/drop.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"

[overview]
zoom = 0.5

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
drag_opacity = 1.0

[appearance.shadow]
enabled = false

[appearance.title_bar]
mode = "off"
height = 40

[[window_rule]]
match.title = "^floater$"
default_floating = true
default_position = { x = 100, y = 100, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

position() { "$UMBRIEL" windows --json | jq -r '.[] | select(.title == "floater") | "\(.x) \(.y)"'; }

FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" floater 300 200 > "$UMBRIEL_RUNTIME_DIR/floater.log" 2>&1 &
for _ in $(seq 80); do
  [[ $(position) == "100 100" ]] && break
  sleep 0.025
done
if [[ $(position) != "100 100" ]]; then
  echo "floater never opened at 100,100: $(position)"
  exit 1
fi

blue_at() { "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "4x4+$1+$2" | awk '{ print $3 }'; }

# The 1280x720 output previews at half size from 320,180, so the card spans 370,230 to 520,330. Dragging it by
# 100,50 on screen moves the window by 200,100.
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
pointer_hold 1280 720 move 445 280 press "$BTN_LEFT" move 495 305 move 545 330 -- release "$BTN_LEFT"
pointer_release
"$UMBRIEL" settle
grim "$IMAGE"
dropped=$(blue_at 600 370)
vacated=$(blue_at 380 240)
if ((dropped < 100 || vacated > 20)); then
  echo "the card returned to its old place after the drop: dropped spot blue $dropped, vacated spot blue $vacated"
  exit 1
fi

"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle
if [[ $(position) != "300 200" ]]; then
  echo "the window did not keep its dropped position: $(position)"
  exit 1
fi

echo "the dropped floating card stayed at its release point (blue $dropped) and the window kept it"

# Floating cards can cross the preview margins even in a workspace without a scrolling strip.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output.HEADLESS-1]
workspace_axis = "vertical"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-set-layout stacking > /dev/null
floater_id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "floater") | .id')

expect_card() {
  local label=$1 x=$2 y=$3 actual
  grim "$IMAGE"
  actual=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'b > 0.9 && r < 0.1 && g < 0.1')
  [[ $actual == "$x $y 150 100" ]] || { echo "$label: expected card at $x,$y, got $actual"; exit 1; }
}

for axis in vertical horizontal; do
  sed -i "s/^workspace_axis = .*/workspace_axis = \"$axis\"/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  for side in before after; do
    "$UMBRIEL" msg window-move-to top_left 300 200 --window "$floater_id" > /dev/null
    "$UMBRIEL" settle
    "$UMBRIEL" msg overview-open > /dev/null
    "$UMBRIEL" settle
    if [[ $axis == vertical ]]; then
      if [[ $side == before ]]; then out_x=315; final_x=305; else out_x=965; final_x=975; fi
      out_y=330
      final_y=330
    else
      out_x=545
      final_x=545
      if [[ $side == before ]]; then out_y=175; final_y=165; else out_y=545; final_y=555; fi
    fi
    pointer_hold 1280 720 move 545 330 press "$BTN_LEFT" move 555 340 \
      -- move "$out_x" "$out_y" mark outside hold move "$final_x" "$final_y" mark continued hold release "$BTN_LEFT"
    pointer_step outside
    expect_card "$axis/$side held outside" "$((out_x - 75))" "$((out_y - 50))"
    [[ $(position) == "300 200" ]] || { echo 'the held card prematurely moved the live window'; exit 1; }
    pointer_step continued
    card_x=$((final_x - 75))
    card_y=$((final_y - 50))
    expect_card "$axis/$side continued outside" "$card_x" "$card_y"
    pointer_release
    "$UMBRIEL" settle
    expect_card "$axis/$side released outside" "$card_x" "$card_y"
    "$UMBRIEL" msg overview-close > /dev/null
    "$UMBRIEL" settle
    expected="$(((card_x - 320) * 2)) $(((card_y - 180) * 2))"
    [[ $(position) == "$expected" ]] || { echo "$axis/$side: expected live position $expected, got $(position)"; exit 1; }
  done
done

echo 'floating cards followed held input and retained drops beyond every preview margin across both workspace axes'

# Far-margin drops keep a reachable sliver on the desktop and show the same placement in the overview.
for layout in stacking scrolling; do
  "$UMBRIEL" msg workspace-set-layout "$layout" > /dev/null
  while read -r axis edge drop_x drop_y world_x world_y preview_x preview_y visible_box; do
    sed -i "s/^workspace_axis = .*/workspace_axis = \"$axis\"/" "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    "$UMBRIEL" msg window-move-to top_left 300 200 --window "$floater_id" > /dev/null
    "$UMBRIEL" settle
    "$UMBRIEL" msg overview-open > /dev/null
    "$UMBRIEL" settle
    pointer_hold 1280 720 move 545 330 press "$BTN_LEFT" move 555 340 move "$drop_x" "$drop_y" \
      -- release "$BTN_LEFT"
    expect_card "$layout/$edge held far outside" "$((drop_x - 75))" "$((drop_y - 50))"
    pointer_release
    "$UMBRIEL" settle
    expect_card "$layout/$edge reachable drop" "$preview_x" "$preview_y"
    "$UMBRIEL" msg overview-close > /dev/null
    "$UMBRIEL" settle
    [[ $(position) == "$world_x $world_y" ]] \
      || { echo "$layout/$edge: expected reachable origin $world_x,$world_y, got $(position)"; exit 1; }
    grim "$IMAGE"
    actual=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'b > 0.9 && r < 0.1 && g < 0.1')
    [[ $actual == "$visible_box" ]] \
      || { echo "$layout/$edge: expected visible window $visible_box, got $actual"; exit 1; }
  done <<'CASES'
vertical left 180 330 -225 200 208 280 0 200 75 200
vertical right 1100 330 1205 200 923 280 1205 200 75 200
horizontal top 545 80 300 -150 470 105 300 0 300 50
horizontal bottom 545 650 300 670 470 515 300 670 300 50
CASES
done

# A title bar remains reachable below a real exclusive zone.
sed -i 's/^mode = "off"$/mode = "forced"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg window-move-to top_left 300 200 --window "$floater_id" > /dev/null
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 96 > "$UMBRIEL_RUNTIME_DIR/drop-panel.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/drop-panel.log" ready 1 0.025
"$UMBRIEL" settle
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
pointer_hold 1280 720 move 545 330 press "$BTN_LEFT" move 555 340 move 545 80 -- release "$BTN_LEFT"
pointer_release
"$UMBRIEL" settle
expect_card 'reachable title bar' 470 248
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle
[[ $(position) == '300 136' ]] || { echo "the drop hid the title bar behind the panel: $(position)"; exit 1; }

echo 'far-margin drops kept floats reachable in both layouts and title bars below the reserved panel'
