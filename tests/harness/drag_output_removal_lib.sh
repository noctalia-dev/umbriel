# Shared by the drag/output_removal_* checks. A monitor goes away while something is dragged from HEADLESS-1 to HEADLESS-2:
# a tile, a floating window, a toplevel its client drags, a client's data, or an overview card. The window lands whole on
# the monitor that is left, nothing of it stays behind in the drag's own layer, and the pointer and the keyboard work
# afterwards.
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272 RED='r > 0.9 && g < 0.1 && b < 0.1'

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[colors]
backdrop = "#000000FF"
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
drag_opacity = 1.0
[appearance.shadow]
enabled = false
[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"
[overview]
zoom = 0.5
background_blur = false
shortcuts = false
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
[[window_rule]]
match.title = "^(tile|card|float|toplevel-drag-(source|window))$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^(float|toplevel-drag-source)$"
default_floating = true
default_floating_size_px = { width = 400, height = 300 }
default_position = { x = 100, y = 100, anchor = "top_left" }
[[window_rule]]
match.title = "^peer$"
default_output = "HEADLESS-2"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

field() { window_by_title "$1" | jq -r ".$2"; }
fail() {
  echo "$1: $("$UMBRIEL" windows --json)"
  exit 1
}
open() { # title, colour
  FOLLOW_CONFIGURES=1 FILL_COLOR=$2 "$UMBRIEL_UNMAP_CLIENT" "$1" 400 300 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
}
other_output() { if [[ $1 == HEADLESS-1 ]]; then echo HEADLESS-2; else echo HEADLESS-1; fi; }
left_edge() { if [[ $1 == HEADLESS-1 ]]; then echo 0; else echo 1280; fi; }

# The dragged window is part of $3 and drawn there exactly where it is, or not at all on a workspace that is not shown.
assert_landed() { # when, title, output
  local window x y w h visible drawn expected='0 0 0 0'
  "$UMBRIEL" settle > /dev/null
  window=$(window_by_title "$2")
  [[ $(jq -r .output <<< "$window") == "$3" ]] || fail "$1: '$2' is not on $3"
  jq -e '.floating or .column >= 0' <<< "$window" > /dev/null || fail "$1: '$2' never got back into a layout"
  read -r x y w h visible < <(jq -r '"\(.x) \(.y) \(.w) \(.h) \(.visible)"' <<< "$window")
  x=$((x - $(left_edge "$3")))
  if [[ $visible == true ]]; then
    # A floating window may reach past the edge, as after any drop, as long as enough of it stays to grab.
    ((x + w > 1280)) && w=$((1280 - x))
    ((y + h > 720)) && h=$((720 - y))
    ((x >= 0 && y >= 0 && w >= 75 && h >= 75)) || fail "$1: '$2' is outside $3"
    expected="$x $y $w $h"
  fi
  # A toplevel drag's window has its client's own colours, and the open overview shows it as a card.
  if [[ $2 != toplevel-* && ${4:-} != overview ]]; then
    grim -o "$3" "$UMBRIEL_RUNTIME_DIR/landed.png"
    drawn=$("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/landed.png" bbox "$RED")
    [[ $drawn == "$expected" ]] || fail "$1: '$2' is drawn at '$drawn', expected '$expected'"
  fi
}

# A click reaches a window the drag had nothing to do with, and so does typing.
assert_input_works() { # when, output
  local x y log=$UMBRIEL_RUNTIME_DIR/after.log
  "$UMBRIEL_SEAT_LOG_CLIENT" after > "$log" 2>&1 &
  local client=$!
  await_window after
  "$UMBRIEL" msg window-focus "$(field after id)" > /dev/null
  "$UMBRIEL" settle > /dev/null
  read -r x y < <(window_by_title after | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move $((x - $(left_edge "$2"))) "$y" click "$BTN_LEFT"
  [[ $(field after active) == true ]] || fail "$1: the window clicked is not the active one"
  await_lines "$log" 'pointer-button code=272 state=pressed' 1
  "$UMBRIEL_POINTER_CLIENT" 1 1 keyboard-only tap 30
  await_lines "$log" 'keyboard-key code=30 state=pressed' 1
  kill "$client"
  await_window_closed after
}

grab_point() { window_by_title "$1" | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"'; }

# Runs every kind of drag and unplugs $1 in the middle of each.
drag_while_losing() {
  local removed=$1 left kind when dragged x y log client control status
  left=$(other_output "$removed")
  for kind in tile float card toplevel data; do
    when="$kind drag losing $removed"
    open peer 0xFF00FF00
    dragged=$kind
    case $kind in
      tile | float)
        open "$kind" 0xFFFF0000
        "$UMBRIEL" settle > /dev/null
        read -r x y < <(grab_point "$kind")
        pointer_hold 2560 720 move "$x" "$y" mod logo press "$BTN_LEFT" move $((x + 60)) "$y" move 1920 360 \
          -- release "$BTN_LEFT" mod none
        ;;
      card)
        open card 0xFFFF0000
        "$UMBRIEL" msg overview-open > /dev/null
        "$UMBRIEL" settle > /dev/null
        read -r x y < <(grab_point card)
        # Both outputs are previewed at half size around their centre.
        pointer_hold 2560 720 move $((320 + x / 2)) $((180 + y / 2)) press "$BTN_LEFT" move $((360 + x / 2)) 360 move 1920 360 \
          -- release "$BTN_LEFT"
        ;;
      toplevel)
        dragged=toplevel-drag-window
        log=$UMBRIEL_RUNTIME_DIR/toplevel-$removed.log
        mkfifo "$UMBRIEL_RUNTIME_DIR/toplevel-$removed"
        "$UMBRIEL_DRAG_CLIENT" toplevel < "$UMBRIEL_RUNTIME_DIR/toplevel-$removed" > "$log" 2>&1 &
        client=$!
        exec {control}> "$UMBRIEL_RUNTIME_DIR/toplevel-$removed"
        await_lines "$log" ready 1
        "$UMBRIEL" settle > /dev/null
        pointer_hold 2560 720 move 200 200 press "$BTN_LEFT" -- move 1920 360 mark over hold release "$BTN_LEFT"
        await_lines "$log" tear-off-mapped 1
        pointer_step over
        ;;
      data)
        # The drag's origin is a layer surface in the corner of the output the pointer is on.
        "$UMBRIEL_POINTER_CLIENT" 2560 720 move 640 360
        log=$UMBRIEL_RUNTIME_DIR/data-$removed.log
        "$UMBRIEL_DRAG_CLIENT" > "$log" 2>&1 &
        client=$!
        await_lines "$log" ready 1
        "$UMBRIEL" settle > /dev/null
        pointer_hold 2560 720 move 32 32 press "$BTN_LEFT" move 1920 360 -- release "$BTN_LEFT"
        await_lines "$log" drag-started 1
        ;;
    esac
    "$UMBRIEL" settle > /dev/null
    # Whatever is dragged really is in the air, over the second output.
    case $kind in
      tile | card) [[ $(field "$kind" column) == -1 ]] || fail "$when: the window was never lifted" ;;
      float | toplevel) (($(field "$dragged" x) > 1280)) || fail "$when: the window does not follow the pointer" ;;
    esac

    "$UMBRIEL" output-destroy "$removed" > /dev/null
    case $kind-$removed in
      data-*) ;;
      card-HEADLESS-1) assert_landed "$when" card "$left" overview ;;
      # The card is still held on the monitor it came from, and lands there on release.
      card-HEADLESS-2) [[ $(field card output) == HEADLESS-1 ]] || fail "$when: the card left its monitor" ;;
      *) assert_landed "$when" "$dragged" "$left" ;;
    esac
    pointer_release
    [[ $kind == card ]] && "$UMBRIEL" msg overview-close > /dev/null
    [[ $kind == data ]] || assert_landed "$when, then released" "$dragged" "$left"
    case $kind in
      data)
        # The client leaves with the layer surface its monitor took along, and else hears that its drag ended.
        status=0
        wait "$client" || status=$?
        if [[ $removed == HEADLESS-2 ]]; then
          ((status == 0)) || fail "$when: the drag's client failed: $(< "$log")"
          await_lines "$log" drag-cancelled 1
        fi
        ;;
      toplevel)
        printf 'dq\n' >&"$control"
        wait "$client"
        exec {control}>&-
        ;;
      *)
        "$UMBRIEL" msg window-close "$(field "$kind" id)" > /dev/null
        await_window_closed "$kind"
        ;;
    esac
    assert_input_works "$when" "$left"

    "$UMBRIEL" msg window-close "$(field peer id)" > /dev/null
    await_window_closed peer
    "$UMBRIEL" output-create "$removed" > /dev/null
    "$UMBRIEL" settle > /dev/null
  done
}
