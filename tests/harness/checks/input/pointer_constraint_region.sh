#!/usr/bin/env bash
# Pointer constraints with a region must wait until the pointer enters that
# region instead of activating outside and freezing motion. Updating an active
# confined pointer's region to exclude the current cursor must warp the pointer
# into the new region, and updating a pending constraint's region to cover the
# cursor must activate it.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly LOG="$UMBRIEL_RUNTIME_DIR/constraint-region.log"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[layout.scrolling]
default_extent_fraction = 1.0
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$UMBRIEL_RUNTIME_DIR/constraint-region-control"
exec 8<> "$UMBRIEL_RUNTIME_DIR/constraint-region-control"
POINTER_CONSTRAINT_CONTROL=1 "$CLIENT" region-client <&8 > "$LOG" 2>&1 &

for _ in $(seq 100); do
  [[ $("$UMBRIEL" windows --json | jq length) == 1 ]] && break
  sleep 0.025
done
"$UMBRIEL" settle > /dev/null

read -r wx wy ww wh < <("$UMBRIEL" windows --json | jq -r '.[0] | "\(.x) \(.y) \(.w) \(.h)"')
cy=$((wy + wh / 2))
left_x=$((wx + ww / 4))
right_x=$((wx + ww * 3 / 4))

control() {
  local cmd=$1 n
  n=$(events "$LOG" "constraint-command $cmd")
  printf '%s' "$cmd" >&8
  await_events "$LOG" "constraint-command $cmd" "$((n + 1))" "command $cmd"
}

position() {
  local n
  n=$(events "$LOG" 'pointer-position')
  printf p >&8
  await_events "$LOG" 'pointer-position' "$((n + 1))" 'pointer-position'
  read -r px py < <(sed -n 's/pointer-position x=\([-0-9]*\) y=\([-0-9]*\)/\1 \2/p' "$LOG" | tail -1)
}

assert_x_in() {
  position
  if ((px < $1 || px > $2)); then
    echo "pointer x=$px outside expected $1..$2 (y=$py)"
    exit 1
  fi
}

# 1. Confined pointer requested while pointer is outside [0, ww/2) stays pending
#    and does not freeze motion; entering [0, ww/2) activates confinement.
"$POINTER" 1280 720 move "$right_x" "$cy" > /dev/null
await_events "$LOG" 'pointer-enter$' 1 'initial enter'
control c
if (( $(events "$LOG" 'pointer-confined$') != 0 )); then
  echo "confined pointer activated while cursor was outside its region"
  exit 1
fi
"$POINTER" 1280 720 relative 20 0 > /dev/null
assert_x_in $((ww * 3 / 4 + 18)) $((ww * 3 / 4 + 22))
"$POINTER" 1280 720 move "$left_x" "$cy" > /dev/null
await_events "$LOG" 'pointer-confined$' 1 'confined after entry'
"$POINTER" 1280 720 relative 2000 0 > /dev/null
assert_x_in $((ww / 2 - 2)) $((ww / 2))

# 2. Moving the active confined region to [ww/2, ww) warps the pointer inside
#    the new region and confines subsequent motion to the right half.
control r
assert_x_in $((ww / 2)) "$ww"
"$POINTER" 1280 720 relative -2000 0 > /dev/null
assert_x_in $((ww / 2)) $((ww / 2 + 2))
"$POINTER" 1280 720 relative 40 0 > /dev/null
assert_x_in $((ww / 2 + 38)) $((ww / 2 + 42))
control u

# 3. Updating a pending constraint's region to cover the stationary pointer
#    activates it immediately.
"$POINTER" 1280 720 move "$right_x" "$cy" > /dev/null
confined_before=$(events "$LOG" 'pointer-confined$')
control c
if (( $(events "$LOG" 'pointer-confined$') != confined_before )); then
  echo "pending confined pointer activated outside its region"
  exit 1
fi
control r
await_events "$LOG" 'pointer-confined$' "$((confined_before + 1))" 'confined after set_region'
control u

# 4. Locked pointer with a region also waits for entry, and set_region on an
#    already-active lock does not unlock it.
"$POINTER" 1280 720 move "$right_x" "$cy" > /dev/null
control L
if (( $(events "$LOG" 'pointer-locked$') != 0 )); then
  echo "locked pointer activated while cursor was outside its region"
  exit 1
fi
"$POINTER" 1280 720 move "$left_x" "$cy" > /dev/null
await_events "$LOG" 'pointer-locked$' 1 'locked after entry'
control r
position # The region change is applied after the commit; a second round trip waits for it.
if (( $(events "$LOG" 'pointer-unlocked$') != 0 )); then
  echo "set_region unlocked an already-active locked pointer"
  exit 1
fi
control u

# 5. A region change while a screenshot selection borrows the cursor moves the
#    confined pointer once the selection returns it, not the selection.
"$POINTER" 1280 720 move "$left_x" "$cy" > /dev/null
confined_before=$(events "$LOG" 'pointer-confined$')
control c
await_events "$LOG" 'pointer-confined$' "$((confined_before + 1))" 'confined before the selection'
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
"$POINTER" 1280 720 move "$((wx + 20))" "$((wy + 20))" > /dev/null
control r
"$POINTER" 1280 720 tap 1 > /dev/null
assert_x_in $((ww / 2)) "$ww"
"$POINTER" 1280 720 relative -2000 0 > /dev/null
assert_x_in $((ww / 2)) $((ww / 2 + 2))
"$POINTER" 1280 720 relative 40 0 > /dev/null
assert_x_in $((ww / 2 + 38)) $((ww / 2 + 42))
control u

# 6. A constraint requested while the selection holds pointer focus activates
#    when the selection ends, without waiting for the pointer to move.
"$POINTER" 1280 720 move "$left_x" "$cy" > /dev/null
position
confined_before=$(events "$LOG" 'pointer-confined$')
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
control c
if (( $(events "$LOG" 'pointer-confined$') != confined_before )); then
  echo "confined pointer activated during a screenshot selection"
  exit 1
fi
"$POINTER" 1280 720 tap 1 > /dev/null
await_events "$LOG" 'pointer-confined$' "$((confined_before + 1))" 'confined after the selection'
control u

# 7. A region with no reachable point releases the confinement. For a oneshot
#    constraint that also destroys it, which must not happen while the commit
#    that changed the region is still being handled.
readonly LAYER="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
output=$("$UMBRIEL" outputs --json | jq -r '.[0].name')
"$LAYER" "$output" 0 overlay-layer keyboard=none > "$UMBRIEL_RUNTIME_DIR/constraint-region-layer.log" 2>&1 &
for _ in $(seq 100); do
  [[ $("$UMBRIEL" layers --json | jq '[.. | objects | select(.namespace? == "umbriel-output-restore-regression")] | length') -ge 1 ]] && break
  sleep 0.025
done
"$UMBRIEL" settle > /dev/null
for lifetime in c o; do
  "$POINTER" 1280 720 move "$left_x" "$cy" > /dev/null
  confined_before=$(events "$LOG" 'pointer-confined$')
  unconfined_before=$(events "$LOG" 'pointer-unconfined$')
  control "$lifetime"
  await_events "$LOG" 'pointer-confined$' "$((confined_before + 1))" "confined before the unreachable region ($lifetime)"
  control t
  await_events "$LOG" 'pointer-unconfined$' "$((unconfined_before + 1))" "released by the unreachable region ($lifetime)"
  "$POINTER" 1280 720 relative 20 0 > /dev/null
  assert_x_in $((ww / 4 + 18)) $((ww / 4 + 22))
  control u
done

# 8. The overlay covers the middle of the new region but not all of it, so the
#    pointer moves to an exposed point and stays confined.
"$POINTER" 1280 720 move "$left_x" "$cy" > /dev/null
confined_before=$(events "$LOG" 'pointer-confined$')
unconfined_before=$(events "$LOG" 'pointer-unconfined$')
control c
await_events "$LOG" 'pointer-confined$' "$((confined_before + 1))" 'confined before the partly covered region'
control T
assert_x_in 0 300
if (( $(events "$LOG" 'pointer-unconfined$') != unconfined_before )); then
  echo "a partly covered region released the confinement"
  exit 1
fi
"$POINTER" 1280 720 relative 2000 0 > /dev/null
assert_x_in 298 300
control u

# 9. Shrinking the centered window moves its left edge right, so the pointer is
#    still inside the region afterwards. The resize must not release the
#    confinement, which would destroy a oneshot constraint.
resize_x=$((wx + ww / 2 - 40))
"$POINTER" 1280 720 move "$resize_x" "$cy" > /dev/null
confined_before=$(events "$LOG" 'pointer-confined$')
unconfined_before=$(events "$LOG" 'pointer-unconfined$')
control o
await_events "$LOG" 'pointer-confined$' "$((confined_before + 1))" 'confined before the resize'
"$UMBRIEL" msg window-set-primary-extent 0.4 > /dev/null
"$UMBRIEL" settle > /dev/null
new_wx=$("$UMBRIEL" windows --json | jq '.[0].x')
assert_x_in $((resize_x - new_wx - 1)) $((resize_x - new_wx + 1))
if (( $(events "$LOG" 'pointer-unconfined$') != unconfined_before )); then
  echo "resizing the window released a confinement that still covers the pointer"
  exit 1
fi
control u

echo "pointer constraint region activation and dynamic set_region verified"
