#!/usr/bin/env bash
# harness: xwayland=true
# X11 clients set _NET_WM_WINDOW_OPACITY on unmanaged helper windows (such as a
# tray bridge's hidden icon container) and on managed windows. Verify initial
# and dynamic opacity updates without repaints, property deletion, overview
# mirrors, reclassification, window-rule multiplication, and fullscreen backdrops.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CAPTURE_LOG="$UMBRIEL_RUNTIME_DIR/xwayland-opacity-capture.log"
readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/xwayland-opacity-layer.log"
readonly SHOT="$UMBRIEL_RUNTIME_DIR/xwayland-opacity-shot.png"
client_pid=

cleanup_client() {
  if [[ -n $client_pid ]]; then
    printf 'quit\n' >&"$control_fd" || true
    wait "$client_pid" || true
    client_pid=
    exec {control_fd}>&-
  fi
}

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
[animation.dim_unfocused]
enabled = false
[colors]
backdrop = "#00FF00FF"
[colors.overview]
background_tint = "#00000000"
workspace_background = "#00FF00FF"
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
[overview]
zoom = 0.5
background_blur = false
workspace_wallpaper = false
shortcuts = false
[output.HEADLESS-1]
mode = "1280x960"
scale = 1
hdr = "off"
[[window_rule]]
match.title = "^xwayland-opacity-managed$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 200, y = 200, anchor = "top_left" }
[[window_rule]]
match.title = "^xwayland-opacity-ruled$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 200, y = 200, anchor = "top_left" }
opacity = 0.5
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null

# Sample points:
# - (16, 16): unmanaged 32x32 window at (0, 0) (the size and place of a tray bridge's container)
# - (350, 300): center of managed 300x200 window at (200, 200)
# - (495, 390): same managed window's center inside zoom=0.5 overview (320 + 350/2, 240 + 300/2)
CAPTURE_PROBES='16 16 350 300 495 390' "$UMBRIEL_CAPTURE_CLIENT" --output HEADLESS-1 > "$CAPTURE_LOG" 2>&1 &
await_lines "$CAPTURE_LOG" 'probe HEADLESS-1 .*x=16 y=16 rgb=00ff00' 1 0.01

send() { printf '%s\n' "$@" >&"$control_fd"; }
mark() { echo $(($(wc -l < "$CAPTURE_LOG") + 1)); }

start_client() {
  local title=$1 fifo="$UMBRIEL_RUNTIME_DIR/$1.control"
  client_log="$UMBRIEL_RUNTIME_DIR/$title.log"
  rm -f "$fifo"
  mkfifo "$fifo"
  exec {control_fd}<> "$fifo"
  "$UMBRIEL_XWAYLAND_POPUP_CLIENT" "$title" <&"$control_fd" > "$client_log" 2>&1 &
  client_pid=$!
  await_lines "$client_log" 'ready ' 1 0.01
}

run_cmd() {
  local cmd=$1 count
  count=$(events "$client_log" "done $cmd$")
  send "$cmd"
  await_lines "$client_log" "done $cmd$" "$((count + 1))" 0.01
}

rgb_close() {
  local r=$1 g=$2 b=$3 er=$4 eg=$5 eb=$6 tol=${7:-4}
  ((r >= er - tol && r <= er + tol && g >= eg - tol && g <= eg + tol && b >= eb - tol && b <= eb + tol))
}

await_probe_rgb() {
  local since=$1 x=$2 y=$3 er=$4 eg=$5 eb=$6 label=$7 hex=
  for _ in $(seq 120); do
    hex=$(tail -n +"$since" "$CAPTURE_LOG" | sed -n "s/^probe HEADLESS-1 .*x=$x y=$y rgb=\([0-9a-f]\{6\}\)$/\1/p" | tail -n 1)
    if [[ -n $hex ]] && rgb_close "$((16#${hex:0:2}))" "$((16#${hex:2:2}))" "$((16#${hex:4:2}))" "$er" "$eg" "$eb"; then
      return 0
    fi
    sleep 0.01
  done
  echo "$label: pixel ($x,$y) got rgb=${hex:-<none>}, expected ~($er,$eg,$eb)"
  tail -n 20 "$CAPTURE_LOG"
  exit 1
}

expect_output_pixel() {
  local x=$1 y=$2 er=$3 eg=$4 eb=$5 label=$6 r g b
  rm -f "$SHOT" "$SHOT.part"
  "$UMBRIEL" msg screenshot-output HEADLESS-1 --pipe "cat > '$SHOT.part' && mv '$SHOT.part' '$SHOT'" > /dev/null
  for _ in $(seq 120); do
    [[ -f $SHOT ]] && break
    sleep 0.01
  done
  [[ -f $SHOT ]] || { echo "$label: screenshot-output did not produce $SHOT"; exit 1; }
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$SHOT" pixel "$x" "$y")
  if ! rgb_close "$r" "$g" "$b" "$er" "$eg" "$eb"; then
    echo "$label: pixel ($x,$y) got ($r,$g,$b), expected ~($er,$eg,$eb)"
    exit 1
  fi
}

# 1. Unmanaged override-redirect window with _NET_WM_WINDOW_OPACITY=0 set before map.
# Must never render an opaque frame, then follow dynamic opacity updates without repaints.
start_client xwayland-opacity-unmanaged
run_cmd 'override true'
run_cmd 'geometry 0 0 32 32'
run_cmd 'opacity 0'
since=$(mark)
run_cmd map
await_lines "$client_log" 'mapped$' 1 0.01
"$UMBRIEL" settle > /dev/null
if tail -n +"$since" "$CAPTURE_LOG" | grep -q '^probe HEADLESS-1 .*x=16 y=16 rgb=306090$'; then
  echo 'unmanaged window with initial _NET_WM_WINDOW_OPACITY=0 flashed opaque pixels'
  tail -n 20 "$CAPTURE_LOG"
  exit 1
fi
expect_output_pixel 16 16 0 255 0 'initial unmanaged opacity 0'

since=$(mark)
run_cmd 'opacity 0.5'
await_probe_rgb "$since" 16 16 24 176 72 'unmanaged dynamic opacity 0.5'

since=$(mark)
run_cmd 'opacity 1'
await_probe_rgb "$since" 16 16 48 96 144 'unmanaged dynamic opacity 1'

since=$(mark)
run_cmd 'opacity 0'
await_probe_rgb "$since" 16 16 0 255 0 'unmanaged dynamic opacity 0'

since=$(mark)
run_cmd 'opacity clear'
await_probe_rgb "$since" 16 16 48 96 144 'unmanaged cleared opacity restores opaque'
cleanup_client

# 2. Managed X11 window: initial opacity, dynamic updates, overview mirror, and reclassification.
start_client xwayland-opacity-managed
run_cmd 'opacity 0.5'
since=$(mark)
run_cmd map
await_window xwayland-opacity-managed
"$UMBRIEL" settle > /dev/null
await_probe_rgb "$since" 350 300 24 176 72 'initial managed opacity 0.5'

# Overview mirrors live buffer opacity and updates when _NET_WM_WINDOW_OPACITY changes.
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
since=$(mark)
run_cmd 'opacity 0'
await_probe_rgb "$since" 495 390 0 255 0 'overview card mirrors opacity 0'
since=$(mark)
run_cmd 'opacity 0.5'
await_probe_rgb "$since" 495 390 24 176 72 'overview card mirrors opacity 0.5'
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null

# Reclassifying managed -> unmanaged preserves _NET_WM_WINDOW_OPACITY.
run_cmd 'override true'
"$UMBRIEL" settle > /dev/null
expect_output_pixel 350 300 24 176 72 'opacity survives managed->unmanaged reclassification'
since=$(mark)
run_cmd 'opacity clear'
await_probe_rgb "$since" 350 300 48 96 144 'cleared opacity after reclassification'
cleanup_client

# 3. Rule opacity multiplication and fullscreen backdrop interaction.
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 > "$LAYER_LOG" 2>&1 &
await_lines "$LAYER_LOG" 'ready$' 1 0.01

start_client xwayland-opacity-ruled
run_cmd 'opacity 0.5'
since=$(mark)
run_cmd map
await_window xwayland-opacity-ruled
"$UMBRIEL" settle > /dev/null
# Rule opacity 0.5 * client opacity 0.5 = 0.25 over wallpaper (85, 119, 170):
# R = 0.25*48 + 0.75*85 = 76, G = 0.25*96 + 0.75*119 = 113, B = 0.25*144 + 0.75*170 = 164.
await_probe_rgb "$since" 350 300 76 113 164 'windowed rule * client opacity'

win_id=$(window_by_title xwayland-opacity-ruled | jq -r '.id')
# Window capture isolates client surfaces from compositor rules while honoring client _NET_WM_WINDOW_OPACITY.
win_capture_log="$UMBRIEL_RUNTIME_DIR/xwayland-opacity-window-capture.log"
CAPTURE_PROBES='100 100' "$UMBRIEL_CAPTURE_CLIENT" --window "$win_id" > "$win_capture_log" 2>&1 &
win_capture_pid=$!
win_hex=
for _ in $(seq 120); do
  win_hex=$(sed -n 's/^probe window:[^ ]* .*x=100 y=100 rgb=\([0-9a-f]\{6\}\)$/\1/p' "$win_capture_log" | tail -n 1)
  if [[ -n $win_hex ]] && rgb_close "$((16#${win_hex:0:2}))" "$((16#${win_hex:2:2}))" "$((16#${win_hex:4:2}))" 24 48 72; then
    break
  fi
  sleep 0.01
done
kill "$win_capture_pid" 2>/dev/null || true
wait "$win_capture_pid" 2>/dev/null || true
if [[ -z $win_hex ]] || ! rgb_close "$((16#${win_hex:0:2}))" "$((16#${win_hex:2:2}))" "$((16#${win_hex:4:2}))" 24 48 72; then
  echo "window capture did not apply client opacity alone: got rgb=${win_hex:-<none>}, expected ~(24,48,72)"
  cat "$win_capture_log"
  exit 1
fi

# Fullscreen with opaque_fullscreen = true bypasses rule opacity while preserving client opacity over the backdrop.
since=$(mark)
"$UMBRIEL" msg window-focus "$win_id" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
await_probe_rgb "$since" 350 300 24 176 72 'fullscreen opaque_fullscreen=true preserves client opacity over backdrop'

# Without opaque_fullscreen, rule opacity (0.5) and client opacity (0.5) both apply and drop the backdrop:
# 0.25*(48, 96, 144) + 0.75*(85, 119, 170) = (76, 113, 164).
sed -i 's/^opaque_fullscreen = true$/opaque_fullscreen = false/' "$UMBRIEL_CONFIG"
since=$(mark)
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
await_probe_rgb "$since" 350 300 76 113 164 'fullscreen opaque_fullscreen=false reveals wallpaper through rule * client opacity'
cleanup_client

# Without any window rule opacity, _NET_WM_WINDOW_OPACITY alone drops the fullscreen backdrop when opaque_fullscreen=false:
# 0.5*(48, 96, 144) + 0.5*(85, 119, 170) = (67, 108, 157).
start_client xwayland-opacity-managed
run_cmd 'opacity 0.5'
run_cmd map
await_window xwayland-opacity-managed
win_id=$(window_by_title xwayland-opacity-managed | jq -r '.id')
since=$(mark)
"$UMBRIEL" msg window-focus "$win_id" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
await_probe_rgb "$since" 350 300 67 108 157 'fullscreen opaque_fullscreen=false drops backdrop for client opacity alone'
since=$(mark)
run_cmd 'opacity clear'
await_probe_rgb "$since" 350 300 48 96 144 'clearing client opacity restores opaque fullscreen window'
cleanup_client

echo 'X11 _NET_WM_WINDOW_OPACITY updates unmanaged, managed, overview, reclassified, ruled, and fullscreen windows'
