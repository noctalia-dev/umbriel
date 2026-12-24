#!/usr/bin/env bash
# One material coordinate system across the SSD/client seam; independent alpha masks.
set -euo pipefail
# shellcheck source=../../lib.sh
source "$UMBRIEL_HARNESS_LIB"
# material_frame.sh supplies a border width and shader chain for the same pixel checks.
border_width=${1:-0}
frame_shader=${2:-'shader = "frame.glsl"'}
cat > "$UMBRIEL_RUNTIME_DIR/frame.glsl" <<'GLSL'
vec4 backdrop(vec2 uv) { return vec4(uv.y, 0.2, 0.4, 1.0); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<CONFIG
[animation]
enabled = false
[appearance]
border_width = $border_width
outer_border_width = 0
corner_radius = 10
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false
[appearance.title_bar]
mode = "forced"
height = 40
[colors]
backdrop = "#004000FF"
[colors.title_bar]
background = "#0000000D"
background_unfocused = "#0000000D"
[effects]
in_capture = true
[effects.preset.glass]
kind = "backdrop"
$frame_shader
[effects.preset.glass.backdrop_input]
blur_radius = 5
blur_passes = 3
padding = 32
include_title_bar = true
[[window_rule]]
match.title = "^glass-frame$"
default_floating = true
backdrop_effect = "glass"
blur_ignore_alpha = 0.01
default_position = { x = 100, y = 160, anchor = "top_left" }
[output."HEADLESS-1"]
scale = 1.0
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
mkfifo "$UMBRIEL_RUNTIME_DIR/client.fifo"
exec {client_fd}<>"$UMBRIEL_RUNTIME_DIR/client.fifo"
client_pid=
start_client() {
  if [[ -n $client_pid ]]; then
    kill "$client_pid"
    wait "$client_pid" || true
  fi
  REPAINT_ON_STDIN=1 FILL_COLOR=$1 "$UMBRIEL_UNMAP_CLIENT" glass-frame 400 300 \
    <"$UMBRIEL_RUNTIME_DIR/client.fifo" > "$UMBRIEL_RUNTIME_DIR/client-$2.log" 2>&1 &
  client_pid=$!
  await_lines "$UMBRIEL_RUNTIME_DIR/client-$2.log" mapped 1
}
start_client 0x0D000000 first
image="$UMBRIEL_RUNTIME_DIR/frame.png"
capture() {
  "$UMBRIEL" settle > /dev/null
  read -r x y w < <("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "glass-frame") | "\(.x) \(.y) \(.w)"')
  grim -o HEADLESS-1 "$image"
}
sample() {
  local px py
  read -r px py < <(awk -v x="$1" -v y="$2" -v s="$scale" 'BEGIN {printf "%d %d\n", (x+0.5)*s, (y+0.5)*s}')
  "$UMBRIEL_PIXEL_PROBE" "$image" pixel "$px" "$py"
}
for scale in 1.0 1.25; do
  sed -i "s/^scale = .*/scale = $scale/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  capture
  read -r tr tg tb < <(sample "$((x+w/2))" "$((y-4))")
  read -r cr cg cb < <(sample "$((x+w/2))" "$((y+3))")
  # Shared frame UV: both sides lie near 40/(300+40), not 1 and 0.
  ((tr > 20 && tr < 35 && cr > 25 && cr < 40 && cr-tr >= 0 && cr-tr < 10)) || {
    echo "split material at scale $scale: title=$tr,$tg,$tb client=$cr,$cg,$cb"; exit 1;
  }
  ((tg > 44 && tg < 53 && cg > 44 && cg < 53 && tb > 92 && cb > 92 && tb < 103 && cb < 103))
  read -r hr _ _ < <(sample "$((x+w/2))" "$((y-1))")
  ((hr > tr+5 && hr < tr+35)) || { echo "missing or heavy hairline: $hr vs $tr"; exit 1; }
  read -r r g b < <(sample "$x" "$((y-40))")
  ((r < 5 && b < 5)) || { echo 'glass escaped rounded frame corner'; exit 1; }
done
# Opt-out restores existing separate-title-bar shader coordinates.
sed -i 's/include_title_bar = true/include_title_bar = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
capture
read -r r _ _ < <(sample "$((x+w/2))" "$((y-4))")
((r > 200)) || { echo "opt-out did not restore title-bar coordinates: $r"; exit 1; }
sed -i 's/include_title_bar = false/include_title_bar = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
# A fully clear client must not suppress the title bar or gain unwanted glass.
start_client 0x00000000 clear
capture
read -r r _ b < <(sample "$((x+w/2))" "$((y-4))")
((r > 20 && r < 35 && b > 92))
read -r r g b < <(sample "$((x+w/2))" "$((y+10))")
((r < 5 && g > 59 && g < 69 && b < 5)) || { echo "clear client acquired glass: $r $g $b"; exit 1; }
# An opaque client still leaves the header's independent glass visible.
echo B >&"$client_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/client-clear.log" repainted 1
capture
read -r r _ b < <(sample "$((x+w/2))" "$((y-4))")
((r > 20 && r < 35 && b > 92))
read -r r g b < <(sample "$((x+w/2))" "$((y+10))")
((r < 5 && g < 5 && b > 250))
# Run the actual material too, preserving idle scheduling after reload.
cp "$UMBRIEL_REPO/examples/effects/backdrop/glass/shader.glsl" "$UMBRIEL_RUNTIME_DIR/frame.glsl"
start_client 0x0D000000 material
"$UMBRIEL" msg config-reload > /dev/null
capture
read -r r g b < <(sample "$((x+w/2))" "$((y-4))")
read -r r2 g2 b2 < <(sample "$((x+w/2))" "$((y+3))")
((r-r2 >= -2 && r-r2 <= 2 && g-g2 >= -2 && g-g2 <= 2 && b-b2 >= -2 && b-b2 <= 2)) || {
  echo "real material seam: $r $g $b / $r2 $g2 $b2"; exit 1;
}
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add == 0' > /dev/null
# A remapped window creates its title bar after its backdrop node, and the title fill must still draw above the glass.
sed -i 's/^background = "#0000000D"$/background = "#FF000080"/; s/^background_unfocused = "#0000000D"$/background_unfocused = "#FF000080"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
kill "$client_pid"
wait "$client_pid" || true
REMAP_ON_STDIN=1 FILL_COLOR=0x0D000000 "$UMBRIEL_UNMAP_CLIENT" glass-frame 400 300 \
  <"$UMBRIEL_RUNTIME_DIR/client.fifo" > "$UMBRIEL_RUNTIME_DIR/client-remap.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/client-remap.log" mapped 1
"$UMBRIEL" msg window-close > /dev/null
await_lines "$UMBRIEL_RUNTIME_DIR/client-remap.log" unmapped 1
echo x >&"$client_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/client-remap.log" mapped 2
capture
read -r r g b < <(sample "$((x+w/2))" "$((y-20))")
((r > 110)) || { echo "glass covered the remapped title bar: $r $g $b"; exit 1; }
echo 'shared frame coordinates, hairline, clipping, independent alpha, reload, remap, fractional scale and idle scheduling verified'

# The configurable frosted lens must reach both halves with native blur disabled.
sed -i 's/^background = "#FF000080"$/background = "#0000000D"/; s/^background_unfocused = "#FF000080"$/background_unfocused = "#0000000D"/' "$UMBRIEL_CONFIG"
cp "$UMBRIEL_REPO/examples/effects/backdrop/liquid-glass/shader.glsl" "$UMBRIEL_RUNTIME_DIR/frame.glsl"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[effects.preset.glass.glass]
tint = "#FF00FFFF"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
capture
# The multipass fixture subtracts 0.1 from blue after the saturated tint.
for dy in -4 3; do
  read -r r g b < <(sample "$((x+w/2))" "$((y+dy))")
  ((r > 225 && g < 10 && b > 210)) || { echo "liquid glass tint at $dy: $r $g $b"; exit 1; }
done
