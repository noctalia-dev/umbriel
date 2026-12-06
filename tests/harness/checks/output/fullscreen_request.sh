#!/usr/bin/env bash
# harness: outputs=2
# Fullscreen output requests select both the configured size and the output that actually displays the client.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[output.HEADLESS-1]
position = [0, 0]
workspaces = ["HOME", "RULE_HOME"]
[output.HEADLESS-2]
position = [2000, -160]
scale = 1.25
workspaces = 12
[[window_rule]]
match.title = "^fullscreen-anchor-left$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^fullscreen-rule-output$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^fullscreen-rule-workspace$"
default_workspace = "RULE_HOME"
[[window_rule]]
match.title = "^fullscreen-runtime$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^fullscreen-output-match$"
match.output = "HEADLESS-2"
default_floating = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

action() { "$UMBRIEL" msg "$@" > /dev/null; }
window() { "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'; }
focus() { action window-focus-warp "$(window "$1" | jq -r .id)"; }

"$UMBRIEL_UNMAP_CLIENT" fullscreen-anchor-left > "$UMBRIEL_RUNTIME_DIR/anchor-left.log" 2>&1 &
await_window fullscreen-anchor-left
"$UMBRIEL" settle
"$UMBRIEL" outputs --json | jq -e 'any(.[]; .name == "HEADLESS-2" and .logical_size == {width: 1024, height: 576})' > /dev/null

# Each request has its own destination workspace so earlier fullscreen windows stay out of its capture.
next_workspace=2
spawn_case() {
  title=$1
  local timing=$2 color=$3 hint=$5
  expected_color=$4
  shift 5
  action workspace-switch --index "$next_workspace" --output HEADLESS-2
  next_workspace=$((next_workspace + 1))
  focus fullscreen-anchor-left
  log=$UMBRIEL_RUNTIME_DIR/$title.log
  local fifo=$UMBRIEL_RUNTIME_DIR/$title-control
  local -a options=()
  case $timing in
    initial) options+=(REQUEST_FULLSCREEN_BEFORE_INITIAL_COMMIT=1) ;;
    before-map) options+=(REQUEST_FULLSCREEN_BEFORE_MAP=1) ;;
    after-map) options+=(REQUEST_FULLSCREEN=1) ;;
    controlled) options+=(FULLSCREEN_ON_STDIN=1) ;;
  esac
  mkfifo "$fifo"
  exec {control_fd}<>"$fifo"
  env "${options[@]}" "$@" FULLSCREEN_OUTPUT="$hint" LOG_CONFIGURES=1 FILL_COLOR="$color" RESIZE_FILL_COLOR="$color" \
    "$UMBRIEL_UNMAP_CLIENT" "$title" 320 240 < "$fifo" > "$log" 2>&1 &
}

expect_fullscreen() {
  local output=$1 geometry first_configure actual expected_w expected_h matched=false
  geometry=$("$UMBRIEL" outputs --json | jq -c --arg name "$output" '.[] | select(.name == $name)')
  expected_w=$(jq -r .logical_size.width <<< "$geometry")
  expected_h=$(jq -r .logical_size.height <<< "$geometry")
  await_lines "$log" 'configured-state=.* fullscreen$' 1 0.025
  first_configure=$(grep -m1 '^configured-state=.* fullscreen$' "$log")
  if [[ $first_configure != "configured-state=${expected_w}x${expected_h} fullscreen" ]]; then
    echo "$title: first fullscreen configure used '$first_configure', expected ${expected_w}x${expected_h} on $output"
    exit 1
  fi
  for _ in $(seq 80); do
    actual=$(window "$title")
    if jq -e --arg output "$output" --argjson geometry "$geometry" '
      .fullscreen and .output == $output
        and .x == $geometry.position.x and .y == $geometry.position.y
        and .w == $geometry.logical_size.width and .h == $geometry.logical_size.height
    ' <<< "$actual" > /dev/null; then
      matched=true
      break
    fi
    sleep 0.025
  done
  [[ $matched == true ]] || { echo "$title: expected fullscreen geometry on $output, got $actual"; exit 1; }
  focus "$title"
  "$UMBRIEL" settle
  local image=$UMBRIEL_RUNTIME_DIR/$title.png width height pixel
  grim -o "$output" "$image"
  IFS=x read -r width height < <("$UMBRIEL_PIXEL_PROBE" "$image" size)
  pixel=$("$UMBRIEL_PIXEL_PROBE" "$image" pixel "$((width / 2))" "$((height / 2))")
  [[ $pixel == "$expected_color" ]] || { echo "$title: $output painted $pixel, expected $expected_color"; exit 1; }
}

spawn_case fullscreen-initial initial 0xFFFF0000 '255 0 0' HEADLESS-2
expect_fullscreen HEADLESS-2
spawn_case fullscreen-before-map before-map 0xFF00FF00 '0 255 0' HEADLESS-2
expect_fullscreen HEADLESS-2
spawn_case fullscreen-after-map after-map 0xFF0000FF '0 0 255' HEADLESS-2
expect_fullscreen HEADLESS-2

# Explicit startup placement remains authoritative, and output matching uses the requested destination.
spawn_case fullscreen-rule-output initial 0xFFFFFF00 '255 255 0' HEADLESS-2
expect_fullscreen HEADLESS-1
spawn_case fullscreen-rule-workspace initial 0xFFFF00FF '255 0 255' HEADLESS-2
expect_fullscreen HEADLESS-1
rule_home=$("$UMBRIEL" workspaces --json | jq -r '.[] | select(.name == "RULE_HOME") | .id')
[[ $(window "$title" | jq -r .workspace) == "$rule_home" ]] || { echo "workspace rule did not select RULE_HOME: $(window "$title")"; exit 1; }
spawn_case fullscreen-output-match initial 0xFF00FFFF '0 255 255' HEADLESS-2
expect_fullscreen HEADLESS-2
[[ $(window "$title" | jq -r .floating) == true ]] || { echo 'requested-output match did not select floating'; exit 1; }

spawn_case fullscreen-no-output initial 0xFF804020 '128 64 32' ''
expect_fullscreen HEADLESS-1

# A mapped request can change outputs even when the window is already fullscreen.
spawn_case fullscreen-runtime controlled 0xFFFFFFFF '255 255 255' HEADLESS-2
await_window "$title"
focus "$title"
echo f >&"$control_fd"
expect_fullscreen HEADLESS-2
action window-move-to-output-left
"$UMBRIEL" settle
[[ $(window "$title" | jq -r .output) == HEADLESS-1 ]] || { echo 'runtime fixture did not move back'; exit 1; }
echo f >&"$control_fd"
expect_fullscreen HEADLESS-2

# wlroots retires the requested output when it is destroyed before the initial configure.
spawn_case fullscreen-output-gone initial 0xFF5A87B4 '90 135 180' HEADLESS-2 MAP_ON_STDIN=1
await_lines "$log" map-pending 1 0.025
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
echo m >&"$control_fd"
expect_fullscreen HEADLESS-1

echo 'fullscreen output hints selected initial and mapped placement, respected startup rules, and survived output removal'
