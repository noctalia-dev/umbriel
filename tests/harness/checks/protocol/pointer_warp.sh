#!/usr/bin/env bash
# wp_pointer_warp_v1 honors valid surface-local warps on the pointer-focused
# surface (including during an implicit button grab) and rejects invalid
# serials, out-of-bounds positions, unfocused surfaces, active pointer locks,
# and targets outside an active confinement region. A warp activates a pending
# confinement but never a hot corner.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly GLOBAL_CLIENT="${UMBRIEL_GLOBAL_CLIENT:-./build-debug/tests/global-client}"
readonly LOG_A="$UMBRIEL_RUNTIME_DIR/warp-a.log"
readonly LOG_B="$UMBRIEL_RUNTIME_DIR/warp-b.log"

"$GLOBAL_CLIENT" wp_pointer_warp_v1 present 1

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[layout.scrolling]
default_extent_fraction = 0.5

[input.focus]
follows_mouse = "off"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$UMBRIEL_RUNTIME_DIR/warp-a-control"
mkfifo "$UMBRIEL_RUNTIME_DIR/warp-b-control"
exec 8<> "$UMBRIEL_RUNTIME_DIR/warp-a-control"
exec 9<> "$UMBRIEL_RUNTIME_DIR/warp-b-control"

# One at a time, so warp-a is the left tile and touches the top-left corner.
POINTER_CONSTRAINT_CONTROL=1 "$CLIENT" warp-a <&8 > "$LOG_A" 2>&1 &
await_window warp-a
POINTER_CONSTRAINT_CONTROL=1 "$CLIENT" warp-b <&9 > "$LOG_B" 2>&1 &
await_window warp-b
"$UMBRIEL" settle > /dev/null

windows=$("$UMBRIEL" windows --json)
id_a=$(jq -r '.[] | select(.title == "warp-a") | .id' <<< "$windows")
id_b=$(jq -r '.[] | select(.title == "warp-b") | .id' <<< "$windows")
read -r ax ay aw ah < <(jq -r '.[] | select(.title == "warp-a") | "\(.x) \(.y) \(.w) \(.h)"' <<< "$windows")
read -r bx by bw bh < <(jq -r '.[] | select(.title == "warp-b") | "\(.x) \(.y) \(.w) \(.h)"' <<< "$windows")
cx=$((ax + aw / 2))
cy=$((ay + ah / 2))

control() {
  local log=$1 fd=$2 cmd=$3 n
  n=$(events "$log" "constraint-command $cmd")
  printf '%s' "$cmd" >&"$fd"
  await_events "$log" "constraint-command $cmd" "$((n + 1))" "command $cmd"
}

position() {
  local log=$1 fd=$2 n
  n=$(events "$log" 'pointer-position')
  printf p >&"$fd"
  await_events "$log" 'pointer-position' "$((n + 1))" 'pointer-position'
  read -r px py < <(sed -n 's/pointer-position x=\([-0-9]*\) y=\([-0-9]*\)/\1 \2/p' "$log" | tail -1)
}

assert_pos() {
  local log=$1 fd=$2 ex=$3 ey=$4
  position "$log" "$fd"
  if ((px < ex - 1 || px > ex + 1 || py < ey - 1 || py > ey + 1)); then
    echo "expected pointer near $ex,$ey, got $px,$py"
    exit 1
  fi
}

assert_active() {
  if [[ $("$UMBRIEL" windows --json | jq -r '.[] | select(.active) | .id') != "$1" ]]; then
    echo "window $1 does not have keyboard focus"
    exit 1
  fi
}

active_workspace() {
  "$UMBRIEL" workspaces --json | jq -r '.[] | select(.active) | .index'
}

# Move pointer onto warp-a and focus it.
"$UMBRIEL" msg window-focus "$id_a" > /dev/null
"$POINTER" 1280 720 move "$cx" "$cy" > /dev/null
await_events "$LOG_A" 'pointer-enter$' 1 'warp-a enter'
assert_pos "$LOG_A" 8 $((aw / 2)) $((ah / 2))

# Valid warp moves the compositor pointer and delivers surface-local motion;
# subsequent relative motion starts from the warped position.
control "$LOG_A" 8 w
assert_pos "$LOG_A" 8 $((aw / 4)) $((ah / 4))
"$POINTER" 1280 720 relative 12 8 > /dev/null
assert_pos "$LOG_A" 8 $((aw / 4 + 12)) $((ah / 4 + 8))

# An invalid serial is rejected.
control "$LOG_A" 8 b
assert_pos "$LOG_A" 8 $((aw / 4 + 12)) $((ah / 4 + 8))

# Valid warp during an implicit pointer grab (button held down).
pointer_hold 1280 720 move "$cx" "$cy" press 272 -- release 272
await_events "$LOG_A" 'pointer-button code=272 state=pressed$' 1 'button press'
control "$LOG_A" 8 W
assert_pos "$LOG_A" 8 $((aw * 3 / 4)) $((ah * 3 / 4))
# Out-of-bounds coordinates are rejected, though a grab would let the pointer leave the surface.
for command in n N; do
  control "$LOG_A" 8 "$command"
  assert_pos "$LOG_A" 8 $((aw * 3 / 4)) $((ah * 3 / 4))
done
# The grab is the user's interaction with the surface, so it does not need keyboard focus as well.
"$UMBRIEL" msg window-focus "$id_b" > /dev/null
control "$LOG_A" 8 w
assert_pos "$LOG_A" 8 $((aw / 4)) $((ah / 4))
"$UMBRIEL" msg window-focus "$id_a" > /dev/null
pointer_release
await_events "$LOG_A" 'pointer-button code=272 state=released$' 1 'button release'
"$POINTER" 1280 720 relative 12 8 > /dev/null
assert_pos "$LOG_A" 8 $((aw / 4 + 12)) $((ah / 4 + 8))

# While confined to the left half [0, aw/2), warping inside succeeds and warping
# outside is rejected.
"$POINTER" 1280 720 move $((ax + aw / 4)) "$cy" > /dev/null
control "$LOG_A" 8 c
await_events "$LOG_A" 'pointer-confined$' 1 'confined'
control "$LOG_A" 8 w
assert_pos "$LOG_A" 8 $((aw / 4)) $((ah / 4))
control "$LOG_A" 8 W
assert_pos "$LOG_A" 8 $((aw / 4)) $((ah / 4))
control "$LOG_A" 8 u

# Warping into the region of a pending confinement activates it, as moving there does.
"$POINTER" 1280 720 move $((ax + aw * 3 / 4)) "$cy" > /dev/null
control "$LOG_A" 8 c
assert_pos "$LOG_A" 8 $((aw * 3 / 4)) $((ah / 2))
if (( $(events "$LOG_A" 'pointer-confined$') != 1 )); then
  echo "confinement activated outside its region"
  exit 1
fi
control "$LOG_A" 8 w
await_events "$LOG_A" 'pointer-confined$' 2 'confined after warping into the region'
control "$LOG_A" 8 u

# While locked, warp_pointer is rejected.
control "$LOG_A" 8 l
await_events "$LOG_A" 'pointer-locked$' 1 'locked'
control "$LOG_A" 8 W
assert_pos "$LOG_A" 8 $((aw / 4)) $((ah / 4))
control "$LOG_A" 8 u

# A hovered window without keyboard focus must not warp the pointer.
"$UMBRIEL" msg window-focus "$id_b" > /dev/null
control "$LOG_A" 8 W
assert_pos "$LOG_A" 8 $((aw / 4)) $((ah / 4))
"$UMBRIEL" msg window-focus "$id_a" > /dev/null

# Keyboard focus alone does not let warp-a take the pointer away from a button held on warp-b.
pointer_hold 1280 720 move $((bx + bw / 2)) $((by + bh / 2)) press 272 -- release 272
await_events "$LOG_B" 'pointer-button code=272 state=pressed$' 1 'warp-b button press'
"$UMBRIEL" msg window-focus "$id_a" > /dev/null
assert_active "$id_a"
control "$LOG_A" 8 w
pointer_release
"$POINTER" 1280 720 relative 12 8 > /dev/null
assert_pos "$LOG_B" 9 $((bw / 2 + 12)) $((bh / 2 + 8))

# An occluded target point on warp-a (covered by a floating overlay) is rejected.
cat >> "$UMBRIEL_CONFIG" <<CONFIG

[[window_rule]]
match.title = "^warp-cover$"
default_floating = true
default_floating_size_px = { width = 200, height = 200 }
default_position = { x = $((ax + aw / 4 - 100)), y = $((ay + ah / 4 - 100)), anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$CLIENT" warp-cover > "$UMBRIEL_RUNTIME_DIR/warp-cover.log" 2>&1 &
await_window warp-cover
"$UMBRIEL" msg window-focus "$id_a" > /dev/null
"$UMBRIEL" settle > /dev/null
"$POINTER" 1280 720 move $((ax + aw * 3 / 4)) $((ay + ah * 3 / 4)) > /dev/null
assert_pos "$LOG_A" 8 $((aw * 3 / 4)) $((ah * 3 / 4))
assert_active "$id_a"
control "$LOG_A" 8 w
"$POINTER" 1280 720 relative 12 8 > /dev/null
assert_pos "$LOG_A" 8 $((aw * 3 / 4 + 12)) $((ah * 3 / 4 + 8))

# Warping into a hot corner does not run its action. The user moving there does.
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[layout]
gap = 0

[hot_corners.top_left]
enabled = true
delay_ms = 0
action = "workspace-switch --index 2"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
control "$LOG_A" 8 z
assert_pos "$LOG_A" 8 0 0
if [[ $(active_workspace) != 1 ]]; then
  echo "a client warp ran the hot corner action"
  exit 1
fi
"$POINTER" 1280 720 relative 1 1 > /dev/null
for _ in $(seq 100); do
  [[ $(active_workspace) == 2 ]] && break
  sleep 0.025
done
if [[ $(active_workspace) != 2 ]]; then
  echo "the warp did not land in the hot corner"
  exit 1
fi

# A warp within a corner that already ran its action does not let it run again.
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" msg window-focus "$id_a" > /dev/null
"$UMBRIEL" settle > /dev/null
"$POINTER" 1280 720 relative 3 3 > /dev/null
assert_pos "$LOG_A" 8 4 4
control "$LOG_A" 8 z
assert_pos "$LOG_A" 8 0 0
"$POINTER" 1280 720 relative 1 1 > /dev/null
if [[ $(active_workspace) != 1 ]]; then
  echo "a client warp re-armed the hot corner"
  exit 1
fi

echo "wp_pointer_warp_v1 honors valid warps and rejects invalid requests"
