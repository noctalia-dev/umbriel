#!/usr/bin/env bash
# window-toggle-floating on a tiled window while the overview is open raises its card into the floating layer, and the
# overview it leaves matches one built fresh after the toggle, shortcut badges included. A tiled window mapped while
# the overview is open stacks its card below the floating ones. Selecting a floating card that another one covers raises
# it before the closing zoom starts, not only once the overview has gone, and the next overview keeps that order. Cards
# of floating and fullscreen windows stack the way focus left the windows.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/overview-floating-stacking.png"
readonly FRESH="$UMBRIEL_RUNTIME_DIR/overview-floating-stacking-fresh.png"
readonly BASE_COLOR=0xFFFF0000
readonly TOGGLED_COLOR=0xFF0000FF

if [[ ! -x $CLIENT ]]; then
  echo "unmap client is not built"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[overview]
background_blur = false

[[window_rule]]
match.title = "^stacking-base$"
default_floating = true
default_floating_size = { width = 1.0, height = 1.0 }
EOF
"$UMBRIEL" msg config-reload > /dev/null

window_of() { "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'; }

spawn() {
  local title=$1 width=$2 height=$3 color=$4
  RESIZE_FILL_COLOR="$color" "$CLIENT" "$title" "$width" "$height" > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  for _ in $(seq 80); do
    [[ -n "$(window_of "$title")" ]] && return 0
    sleep 0.025
  done
  echo "window '$title' never appeared: $(cat "$UMBRIEL_RUNTIME_DIR/$title.log")"
  return 1
}

# The base window is floating from the start and covers the whole usable area, so wherever the toggled window lands
# once it floats, it lands inside the base window's card.
spawn stacking-base 600 400 "$BASE_COLOR"
spawn stacking-toggled 300 200 "$TOGGLED_COLOR"
toggled_id=$(window_of stacking-toggled | jq -r .id)

"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle

"$UMBRIEL" msg window-focus "$toggled_id" > /dev/null
"$UMBRIEL" msg window-toggle-floating > /dev/null
"$UMBRIEL" settle

grim "$IMAGE"

read -r bx by bw bh < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'b > 0.5 && r < 0.2')
if ((bw == 0 && bh == 0)); then
  echo "toggled window's card is fully hidden behind the base window: it was not raised into the floating layer"
  exit 1
fi

"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim "$FRESH"
read -r _ differing < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" diff "$FRESH")
# A GPU with compressed render targets can blend one edge pixel of a badge's label differently for the same draws. A
# changed badge or card differs in far more.
if ((differing > 4)); then
  echo "the live toggle left the overview differing from a fresh one by $differing pixels"
  exit 1
fi

echo "a window toggled floating while the overview is open is raised above a floating window that was already there, as a fresh overview would show it"

# Selection publishes windows state while the closing zoom still withholds keyboard focus.
sed -i '/^\[animation\]$/,/^\[/{s/^enabled = false/enabled = true/;}' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation.overview]
duration_ms = 1000
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg window-move-to top_left 700 8 --window "$toggled_id" > /dev/null
"$UMBRIEL" settle
# The other window must lie wholly inside the base window, so a raised base card hides every pixel of it.
if ! jq -se '
  (.[0] | {x, y, r: (.x + .w), b: (.y + .h)}) as $o | (.[1] | {x, y, r: (.x + .w), b: (.y + .h)}) as $b
  | $o.x >= $b.x and $o.y >= $b.y and $o.r <= $b.r and $o.b <= $b.b
' <(window_of stacking-toggled) <(window_of stacking-base) > /dev/null; then
  echo "the selection fixture needs the other window inside the base window: $(window_of stacking-toggled) $(window_of stacking-base)"
  exit 1
fi
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
base_id=$(window_of stacking-base | jq -r .id)
base_log=$UMBRIEL_RUNTIME_DIR/stacking-base.log
events_file=$UMBRIEL_RUNTIME_DIR/selection-events.jsonl
"$UMBRIEL" subscribe windows > "$events_file" &
await_lines "$events_file" '.' 1 0.025
jq -se --arg id "$toggled_id" 'last.data | any(.[]; .id == $id and .focused and .active)' "$events_file" > /dev/null \
  || { echo 'the selection fixture did not start on the other floating card'; exit 1; }
"$UMBRIEL" clock-freeze
# The other card sits over the base card, so selecting the base card has a stacking change to show.
grim "$IMAGE"
before_click=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'b > 0.5 && r < 0.2')
if ((before_click == 0)); then
  echo 'the selection fixture did not start with the other floating card drawn over the base card'
  exit 1
fi
enters=$(events "$base_log" keyboard-enter)
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 370 480 click 272

selected=false
for _ in $(seq 80); do
  if jq -se --arg id "$base_id" '
    [.[] | select(.event == "windows")] | last | .data | any(.[]; .id == $id and .focused and .active)
  ' "$events_file" > /dev/null; then
    selected=true
    break
  fi
  sleep 0.025
done
[[ $selected == true ]] || { echo "floating selection did not reach the IPC stream during closing: $(cat "$events_file")"; exit 1; }
[[ $(events "$base_log" keyboard-enter) == "$enters" ]] || { echo 'the closing overview returned keyboard focus before its zoom finished'; exit 1; }
# Halfway through the closing zoom the selected card is already raised: the other card lies wholly inside it, so none
# of the other card shows.
"$UMBRIEL" clock-advance 500
grim "$IMAGE"
mid_close=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'b > 0.5 && r < 0.2')
if ((mid_close != 0)); then
  echo "the selected card stayed under the other card during the closing zoom: $mid_close of its pixels showed (#1020)"
  exit 1
fi
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" settle
await_lines "$base_log" keyboard-enter "$((enters + 1))" 0.025

echo 'selecting a covered floating card raised it through the closing zoom, published its focus before closing completed, and returned the keyboard afterward'

# Reopened, the overview stacks the floating cards in the windows' stacking order: the base window the selection
# raised covers the other card, though the other window was mapped later.
"$UMBRIEL" clock-resume
sed -i '/^\[animation\]$/,/^\[/{s/^enabled = true/enabled = false/;}' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim "$IMAGE"
reopened=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'b > 0.5 && r < 0.2')
if ((reopened != 0)); then
  echo "a reopened overview drew $reopened pixels of the other card over the base card the selection raised"
  exit 1
fi

echo 'a reopened overview stacks the floating cards in the windows stacking order'

# A tiled window opened while the overview is up gets its card in the tiled layer, under the floating base window's
# card that covers the whole preview, as a fresh overview would stack it.
spawn stacking-tiled 300 200 0xFF00FF00
"$UMBRIEL" settle
grim "$IMAGE"
covered=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'g > 0.5 && r < 0.2 && b < 0.2')
if ((covered != 0)); then
  echo "a tiled window mapped in the overview drew $covered pixels over the floating window's card"
  exit 1
fi

echo 'a tiled window mapped while the overview is open stacks below the floating cards'

# A fullscreen window covers the floating ones until a floating window takes focus and lifts them above it. The cards
# follow the windows both ways, including for a focus taken while the overview stays open.
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg window-focus "$(window_of stacking-tiled | jq -r .id)" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim "$IMAGE"
base_shown=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.5 && g < 0.2 && b < 0.2')
if ((base_shown != 0)); then
  echo "the focused fullscreen window's card left $base_shown pixels of the floating base card showing"
  exit 1
fi
"$UMBRIEL" msg window-focus "$base_id" > /dev/null
"$UMBRIEL" settle
grim "$IMAGE"
fullscreen_shown=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'g > 0.5 && r < 0.2 && b < 0.2')
if ((fullscreen_shown != 0)); then
  echo "the fullscreen card drew $fullscreen_shown pixels over the floating base card that focus lifted above it"
  exit 1
fi

echo 'overview cards stack floating and fullscreen windows in the order focus left their windows'
