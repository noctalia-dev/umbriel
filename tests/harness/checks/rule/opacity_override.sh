#!/usr/bin/env bash
# Runtime opacity overrides (window-set-opacity / window-modify-opacity) persist across focus changes and
# config-reload, clamp deltas to [0.0, 1.0], target unfocused windows via --window without stealing focus,
# restore rule opacity on reset, and yield to opaque_fullscreen while fullscreen.
set -euo pipefail

# shellcheck source=../../lib.sh
source "$UMBRIEL_HARNESS_LIB"

readonly PRIMARY_APP_ID=opacity-override-primary
readonly SECONDARY_APP_ID=opacity-override-secondary
readonly PRIMARY_TITLE=opacity-override-primary
readonly SECONDARY_TITLE=opacity-override-secondary
readonly PRIMARY_LOG="$UMBRIEL_RUNTIME_DIR/opacity-override-primary.log"
readonly SECONDARY_LOG="$UMBRIEL_RUNTIME_DIR/opacity-override-secondary.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[layout]
default = "dwindle"

[colors]
backdrop = "#00FF00FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
opaque_fullscreen = true

[appearance.title_bar]
mode = "off"

[appearance.shadow]
enabled = false

[appearance.blur]
enabled = false

[[window_rule]]
match.app_id = "^opacity-override-primary$"
opacity = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null

wait_for_fullscreen() {
  local title=$1 expected=$2
  local state=
  for _ in $(seq 60); do
    state=$("$UMBRIEL" tearing --json)
    if jq -e --arg title "$title" ".surfaces[] | select(.title == \$title) | .fullscreen == $expected" \
        <<< "$state" > /dev/null; then
      return 0
    fi
    sleep 0.05
  done
  echo "$title fullscreen state did not become $expected: $state"
  return 1
}

assert_primary_opacity() {
  local label=$1 pct=$2
  local screenshot="$UMBRIEL_RUNTIME_DIR/opacity-override-${label}.png"
  local win win_x win_y win_w win_h red green blue er eg eb=0 tol=15
  win=$(window_by_title "$PRIMARY_TITLE")
  read -r win_x win_y win_w win_h <<< "$(jq -r '"\(.x) \(.y) \(.w) \(.h)"' <<< "$win")"
  grim "$screenshot"
  read -r red green blue <<< "$(
    "$UMBRIEL_PIXEL_PROBE" "$screenshot" mean "40x40+$((win_x + win_w / 2 - 20))+$((win_y + win_h / 2 - 20))"
  )"
  er=$((pct * 255 / 100))
  eg=$(((100 - pct) * 255 / 100))
  if (( red < er - tol || red > er + tol || green < eg - tol || green > eg + tol || blue > eb + tol )); then
    echo "$label: expected ~${pct}% red over green (r=${er} g=${eg} b=${eb}), got r=${red} g=${green} b=${blue}"
    exit 1
  fi
}

assert_focused() {
  local expected_title=$1 label=$2
  local focused_title
  focused_title=$("$UMBRIEL" windows --json | jq -r '.[] | select(.focused == true) | .title')
  if [[ $focused_title != "$expected_title" ]]; then
    echo "$label: expected focus on '$expected_title', got '$focused_title'"
    exit 1
  fi
}

# 1. Baseline rule opacity (0.5) on a solid red client over the green backdrop.
env APP_ID="$PRIMARY_APP_ID" OPAQUE_BUFFER=1 FOLLOW_CONFIGURES=1 FILL_COLOR=0xFFFF0000 \
  "$UMBRIEL_UNMAP_CLIENT" "$PRIMARY_TITLE" 400 300 > "$PRIMARY_LOG" 2>&1 &
await_window "$PRIMARY_TITLE"
"$UMBRIEL" settle
primary_id=$(window_by_title "$PRIMARY_TITLE" | jq -r '.id')
assert_focused "$PRIMARY_TITLE" "initial focus"
assert_primary_opacity "initial-rule-0.5" 50

# 2. Override to 1.0; verify it survives focus change and config-reload.
"$UMBRIEL" msg window-set-opacity 1.0 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "set-1.0" 100

env APP_ID="$SECONDARY_APP_ID" OPAQUE_BUFFER=1 FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF0000FF \
  "$UMBRIEL_UNMAP_CLIENT" "$SECONDARY_TITLE" 400 300 > "$SECONDARY_LOG" 2>&1 &
await_window "$SECONDARY_TITLE"
"$UMBRIEL" settle
assert_focused "$SECONDARY_TITLE" "after spawning secondary"
assert_primary_opacity "after-focus-change-1.0" 100

"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "after-config-reload-1.0" 100

# 3. Target the unfocused primary window with --window without changing focus.
"$UMBRIEL" msg window-set-opacity 0.5 --window "$primary_id" > /dev/null
"$UMBRIEL" settle
assert_focused "$SECONDARY_TITLE" "after unfocused --window set-opacity"
assert_primary_opacity "unfocused-window-0.5" 50

# 4. Focus primary, verify modify-opacity deltas and clamping to 1.0.
"$UMBRIEL" msg window-focus "$primary_id" > /dev/null
"$UMBRIEL" settle
assert_focused "$PRIMARY_TITLE" "after focusing primary"

"$UMBRIEL" msg window-set-opacity 1.0 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "before-modify-1.0" 100

"$UMBRIEL" msg window-modify-opacity -0.4 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "modify-minus-0.4" 60

"$UMBRIEL" msg window-modify-opacity +0.2 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "modify-plus-0.2" 80

"$UMBRIEL" msg window-modify-opacity +0.5 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "modify-clamp-1.0" 100

# 5. Reset restores rule opacity (0.5), then modify-opacity falls back to rule opacity and clamps to 0.0.
"$UMBRIEL" msg window-set-opacity reset > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "reset-rule-0.5" 50

"$UMBRIEL" msg window-modify-opacity +0.2 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "modify-from-reset-0.7" 70

"$UMBRIEL" msg window-modify-opacity -1.0 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "modify-clamp-0.0" 0

# 6. With opaque_fullscreen = true, override 0.4 renders opaque while fullscreen and returns to 0.4 after.
"$UMBRIEL" msg window-set-opacity 0.4 > /dev/null
"$UMBRIEL" settle
assert_primary_opacity "before-fullscreen-0.4" 40

"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
wait_for_fullscreen "$PRIMARY_TITLE" true
"$UMBRIEL" settle
assert_primary_opacity "fullscreen-opaque-1.0" 100

"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
wait_for_fullscreen "$PRIMARY_TITLE" false
"$UMBRIEL" settle
assert_primary_opacity "after-fullscreen-0.4" 40

echo "window opacity overrides persisted across focus/reload, modified/clamped, respected --window, reset, and yielded to opaque_fullscreen"
