# Shared fixture for the SSD title bar checks, using real decoration negotiation.
source "$UMBRIEL_HARNESS_LIB"

title_bar_config() {
  cat >> "$UMBRIEL_CONFIG" <<'EOF'
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "on"
height = 28
[colors.title_bar]
background = "#FF00FFFF"
background_unfocused = "#FF00FFFF"
close = "#00FF00FF"
[[window_rule]]
match.title = "^ssd-float"
default_floating = true
default_floating_size_px = { width = 480, height = 300 }
default_position = { x = 173, y = 109, anchor = "top_left" }
EOF
  "$UMBRIEL" msg config-reload > /dev/null
}

title_bar_window() {
  "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'
}

title_bar_wait_box() {
  local title=$1 expected=$2 actual=
  for _ in $(seq 120); do
    actual=$(title_bar_window "$title" | jq -r '"\(.w)x\(.h)+\(.x)+\(.y)"')
    [[ $actual == "$expected" ]] && return 0
    sleep 0.025
  done
  echo "$title: expected $expected, got $actual"
  return 1
}

title_bar_wait_field() {
  local title=$1 field=$2 expected=$3 actual=
  for _ in $(seq 120); do
    actual=$(title_bar_window "$title" | jq -r --arg field "$field" '.[$field]')
    [[ $actual == "$expected" ]] && return 0
    sleep 0.025
  done
  echo "$title: expected $field=$expected, got $actual"
  return 1
}

title_bar_wait_absent() {
  for _ in $(seq 120); do
    [[ -z $(title_bar_window "$1") ]] && return 0
    sleep 0.025
  done
  echo "$1: window did not close"
  return 1
}

fail() {
  echo "$1"
  exit 1
}

shot() {
  "$UMBRIEL" settle
  grim -o HEADLESS-1 "${1:-$FRAME}"
}

count() {
  "$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$1" "${2:-$BAR}"
}

expect_at_least() {
  local predicate=$1 minimum=$2 what=$3 region=${4:-$BAR} found
  found=$(count "$predicate" "$region")
  ((found >= minimum)) || fail "$what: only $found pixels match '$predicate'"
}

expect_none() {
  local predicate=$1 what=$2 region=${3:-$BAR} found
  found=$(count "$predicate" "$region")
  ((found == 0)) || fail "$what: $found pixels still match '$predicate'"
}

readbacks() {
  local pattern=${1:-'strip read back'} found
  found=$(rg -c "$pattern" "$UMBRIEL_RUNTIME_DIR/compositor.log" || true)
  echo "${found:-0}"
}

# Emit the shared 480x300 floating-window title bar config and reload.
# $1 color_source, $2 match_title (empty omits [[window_rule]]), $3 background, $4 text,
# $5 extra [appearance.title_bar] lines, $6 extra [colors.title_bar] lines, $7 corner_radius,
# $8 [animation] body, $9 extra top-level TOML, $10 background_unfocused, $11 text_unfocused.
title_bar_adaptive_config() {
  local source=$1 match_title=$2 background=${3:-"#FF00FFFF"} text=${4:-"#00000000"}
  local title_bar=${5:-} colors=${6:-} radius=${7:-0} animation=${8:-"enabled = false"} extra=${9:-}
  local background_unfocused=${10:-$background} text_unfocused=${11:-$text}
  {
    cat <<EOF
[general]
xwayland = false
show_cheatsheet = false
autostart = []

[output.HEADLESS-1]
scale = 1.0

[animation]
$animation

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = $radius

[appearance.shadow]
enabled = false

[appearance.blur]
enabled = false

[appearance.title_bar]
mode = "forced"
height = 28
color_source = "$source"
$title_bar

[colors.title_bar]
background = "$background"
background_unfocused = "$background_unfocused"
text = "$text"
text_unfocused = "$text_unfocused"
$colors
EOF
    if [[ -n $extra ]]; then
      printf '\n%s\n' "$extra"
    fi
    if [[ -n $match_title ]]; then
      cat <<EOF

[[window_rule]]
match.title = "$match_title"
default_floating = true
default_floating_size_px = { width = 480, height = 300 }
default_position = { x = 173, y = 109, anchor = "top_left" }
EOF
    fi
  } > "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
}
