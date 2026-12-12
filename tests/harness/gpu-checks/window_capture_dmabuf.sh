#!/usr/bin/env bash
# Run with CHECK_DIR=tests/harness/gpu-checks and a dmabuf-capable render node.
# A scaled capture must deliver real pixels through a client-owned dmabuf,
# including after a live factor change reallocates the buffer.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" capture-dmabuf 200 160 > "$UMBRIEL_RUNTIME_DIR/window.log" 2>&1 &
await_window capture-dmabuf
id=$(window_by_title capture-dmabuf | jq -r .id)
log="$UMBRIEL_RUNTIME_DIR/dmabuf.log"
mkfifo "$UMBRIEL_RUNTIME_DIR/control"
CAPTURE_CONTROL=1 CAPTURE_PROBES='10 10 20 20' "$UMBRIEL_CAPTURE_CLIENT" --window "$id" --capture-scale 0.5 --dmabuf \
  < "$UMBRIEL_RUNTIME_DIR/control" > "$log" 2>&1 &
exec {fd}>"$UMBRIEL_RUNTIME_DIR/control"
await_lines "$log" 'dmabuf-buffer ' 1
# A renderer that cannot draw into a linear buffer (NVIDIA's EGL) gets one in its own layout, which GBM may not map
# for the client; frames and the reallocation are still checked, the pixels are not. A linear buffer is always probed.
await_lines "$log" probe 1
mappable=true
if grep -q '^probe-unmappable ' "$log"; then
  mappable=false
fi
if $mappable; then
  await_lines "$log" "probe window:$id .*x=10 y=10 rgb=00ff00" 1
  await_lines "$log" "probe window:$id .*x=20 y=20 rgb=00ff00" 1
fi
read -r half_width half_height < <(awk '/^constraints / {print $3, $4; exit}' "$log")
printf 'scale 0.25\n' >&"$fd"
await_lines "$log" 'scale-set' 1
await_lines "$log" 'dmabuf-buffer ' 2
if $mappable; then
  await_lines "$log" "probe window:$id .*x=10 y=10 rgb=00ff00" 2
fi
expected_width=$(((half_width + 1) / 2))
expected_height=$(((half_height + 1) / 2))
# The pixel probes above wait for a frame only when the buffer maps, so wait for the resized frame itself.
await_lines "$log" "frame window:$id [0-9]* damage [0-9]* size $expected_width $expected_height\$" 1 || {
  echo "dmabuf capture did not resize to ${expected_width}x${expected_height}"
  exit 1
}
if $mappable; then
  echo 'scaled dmabuf frames preserve pixels and resize after a factor change'
else
  echo 'scaled dmabuf frames resize after a factor change; pixels unchecked: the buffer layout is not mappable here'
fi
