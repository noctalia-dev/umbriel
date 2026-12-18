#!/usr/bin/env bash
# harness: outputs=2
# Change the intended destination after a native peer's opening configure but before its first buffer.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

base=$(cat "$UMBRIEL_CONFIG")
mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec 8<> "$UMBRIEL_RUNTIME_DIR/control"

point() {
  "$UMBRIEL_POINTER_CLIENT" 2560 720 move "$1" 360
  "$UMBRIEL" settle > /dev/null
}

expect() {
  window_by_title "$1" | jq -e "$2" > /dev/null || {
    echo "$phase: expected $1 to satisfy $2: $("$UMBRIEL" windows --json)"
    cat "$log"
    exit 1
  }
}

for phase in tiled fullscreen edges nosize-fullscreen nosize-tiled nosize-floating maximize alone stacking-out stacking-in; do
  log="$UMBRIEL_RUNTIME_DIR/$phase.log"
  # First predict the pad and hide it, then try the reverse by matching only the new title.
  inherit=true
  output=HEADLESS-1
  floating=true
  workspace_layout=dwindle
  pad_layout='layout.mode = "dwindle"'
  workspace_geometry='default_floating_size_px = { width = 880, height = 560 }
default_position = { x = 20, y = 20, anchor = "bottom_right" }'
  renamed_placement='default_floating = true
default_floating_size_px = { width = 520, height = 340 }
default_position = { x = 40, y = 40, anchor = "top_left" }'
  if [[ $phase == nosize-* ]]; then
    workspace_geometry='default_position = { x = 20, y = 20, anchor = "bottom_right" }'
  fi
  case "$phase" in
    tiled) first='default_floating = false'; initial=624x700; floating=false ;;
    nosize-tiled) first='default_floating = false'; initial=624x700 ;;
    nosize-floating) first='default_floating = true'; initial=520x340 ;;
    fullscreen|nosize-fullscreen) first='default_fullscreen = true'; initial=1280x720 ;;
    edges) first='default_maximize_to_edges = true'; initial=1280x720 ;;
    stacking-out)
      first='default_fullscreen = true'
      initial=1280x720
      workspace_layout=stacking
      workspace_geometry=''
      ;;
    stacking-in)
      inherit=false
      output=HEADLESS-2
      first='default_fullscreen = true'
      initial=1280x720
      # Let the scratchpad's default stacking layout turn the incoming tile into a float.
      pad_layout=''
      renamed_placement=''
      ;;
    maximize)
      inherit=false
      output=HEADLESS-2
      first='default_maximize = true'
      initial=1260x700
      ;;
    alone)
      inherit=false
      output=HEADLESS-2
      floating=false
      first=$'match.is_alone = true\ndefault_fullscreen = true'
      initial=1280x720
      ;;
  esac
  cat > "$UMBRIEL_CONFIG" <<CONFIG
$base
[animation]
enabled = false
[input.focus]
follows_mouse = "off"
[layout]
mode = "dwindle"
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
layout.mode = "$workspace_layout"
[[scratchpad]]
name = "tool"
$pad_layout
hide_when_empty = true
[[window_rule]]
match.title = "^independent-peer$"
inherit_scratchpad = $inherit
[[window_rule]]
match.title = "^independent-peer$"
match.output = "$output"
$first
default_floating_size_px = { width = 520, height = 340 }
default_position = { x = 40, y = 40, anchor = "top_left" }
[[window_rule]]
match.title = "^independent-peer$"
match.output = "HEADLESS-2"
default_floating = $floating
$workspace_geometry
[[window_rule]]
match.title = "^renamed-peer$"
inherit_scratchpad = true
$renamed_placement
CONFIG
  "$UMBRIEL" msg config-reload > /dev/null
  point 400
  HOLD_PEER=1 FOLLOW_CONFIGURES=1 LOG_CONFIGURES=1 APP_ID=probe PEER_APP_ID=probe \
    "$UMBRIEL_UNMAP_CLIENT" source 480 300 <&8 > "$log" 2>&1 &
  client=$!
  await_window source
  "$UMBRIEL" msg window-move-to-scratchpad tool > /dev/null
  "$UMBRIEL" msg scratchpad-toggle tool > /dev/null
  point 1920
  expect source '.active and .scratchpad == "tool" and .output == "HEADLESS-1"'
  printf P >&8
  await_lines "$log" "peer-held $initial" 1 0.025

  if [[ $inherit == true ]]; then
    peer=independent-peer
    point 400
    "$UMBRIEL" msg scratchpad-toggle tool > /dev/null
    point 1920
    expect source '(.visible | not)'
    printf C >&8
    await_window "$peer"
    "$UMBRIEL" settle > /dev/null
    expect "$peer" '.active and .output == "HEADLESS-2" and .scratchpad == "" and ((.fullscreen or .maximized) | not)'
    if [[ $phase == tiled ]]; then
      expect "$peer" '(.floating | not)'
      "$UMBRIEL" msg window-toggle-floating > /dev/null
      "$UMBRIEL" settle > /dev/null
    fi
  else
    peer=renamed-peer
    printf TC >&8
    await_window "$peer"
    "$UMBRIEL" settle > /dev/null
    expect "$peer" '.active and .scratchpad == "tool" and .output == "HEADLESS-1" and ((.fullscreen or .maximized) | not)'
  fi
  expect "$peer" '.floating'
  if [[ $phase == nosize-* || $phase == stacking-* ]]; then
    # The client may keep its old buffer. Check the size it actually received from the compositor.
    await_lines "$log" 'peer-reconfigured-size=' 1 0.025
    if [[ $(grep -m1 '^peer-reconfigured-size=' "$log") != peer-reconfigured-size=0x0 ]]; then
      echo "$phase: expected the first configure after map to let the client choose its size"
      cat "$log"
      exit 1
    fi
    if [[ $phase == stacking-* ]]; then
      # This client keeps the oversized buffer on 0x0. Stacking should fit it only after that reply.
      await_lines "$log" 'peer-reconfigured-size=1244x700$' 1 0.025
      "$UMBRIEL" settle > /dev/null
      expect "$peer" '.w == 1244 and .h == 700'
      read -r center_x center_y < <("$UMBRIEL" outputs --json | jq -r --argjson win "$(window_by_title "$peer")" '
        .[] | select(.name == $win.output) | .usable_area | [.x + .width / 2, .y + .height / 2] | @tsv')
      expect "$peer" ".x + .w / 2 == $center_x and .y + .h / 2 == $center_y"
    fi
  elif [[ $inherit == true ]]; then
    expect "$peer" '.w == 880 and .h == 560 and .x == 1660 and .y == 140'
  else
    expect "$peer" '.w == 520 and .h == 340 and .x == 40 and .y == 40'
  fi
  kill "$client"
  wait "$client" || true
  await_window_closed source
  "$UMBRIEL" settle > /dev/null
done
echo "a native peer used map-time geometry and state after hiding its pad or changing its title"
