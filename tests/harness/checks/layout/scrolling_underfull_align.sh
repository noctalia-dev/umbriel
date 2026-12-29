#!/usr/bin/env bash
# Reload alignment on a mapped strip, including after an explicit column-center.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'TOML'

[layout.scrolling]
default_extent_fraction = 0.5
center_underfull_strip = false
TOML
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_SUBSURFACE_CLIENT" strip 640 480 > "$UMBRIEL_RUNTIME_DIR/strip.log" 2>&1 &
await_window strip

geometry() {
  "$UMBRIEL" settle > /dev/null
  window_by_title strip | jq -r '[.x, .w] | @tsv'
}

read -r start width < <(geometry)
echo 'underfull_strip_align = "right"' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
read -r end extent < <(geometry)
echo "start=$start end=$end width=$width"
(( end > start && extent == width && end + width == 1280 - start ))

"$UMBRIEL" msg window-modify-primary-extent 0.1 > /dev/null
read -r grown extent < <(geometry)
(( extent > width && grown + extent == end + width ))

"$UMBRIEL" msg column-center > /dev/null
read -r centered extent < <(geometry)
(( centered > start && centered < grown ))
sed -i '/^underfull_strip_align = /d' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
read -r restored extent < <(geometry)
echo "centered=$centered restored=$restored"
(( restored == start ))

# Changing underfull alignment must preserve an explicit center on an overflowing strip.
for title in middle last; do
  "$UMBRIEL_SUBSURFACE_CLIENT" "$title" 640 480 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
done
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg column-center > /dev/null
"$UMBRIEL" settle > /dev/null
before=$(window_by_title last | jq -r '.x')
echo 'underfull_strip_align = "right"' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
after=$(window_by_title last | jq -r '.x')
echo "overflow centered=$before after reload=$after"
(( before == after ))
