#!/usr/bin/env bash
# Overview cards show application icons only when asked to. Windows of one application share a single lookup, and a
# rule that starts to match while the overview is open replaces its window's icon.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

# The lookup program is found on the compositor's PATH, so the check runs an instance with its own.
readonly run=$UMBRIEL_RUNTIME_DIR/icons
readonly lookups=$run/lookups image=$run/overview.png
mkdir -m 700 "$run" "$run/bin"
touch "$lookups"
cat > "$run/bin/umbriel-app-icon" <<SH
#!/usr/bin/env bash
echo "\$2 \$3" >> "$lookups"
[[ \$3 == /custom.png ]] && pixel='\000\377\000\377' || pixel='\377\000\377\377'
for ((i = 0; i < \$1 * \$1; ++i)); do printf "\$pixel"; done
SH
chmod +x "$run/bin/umbriel-app-icon"

cat >> "$UMBRIEL_CONFIG" <<'TOML'
[animation]
enabled = false
[overview]
shortcuts = false
[[window_rule]]
match.title = "^custom$"
icon = "/custom.png"
TOML
export XDG_RUNTIME_DIR=$run XDG_STATE_HOME=$run/state WAYLAND_DISPLAY=wayland-0 UMBRIEL_SOCKET=$run/umbriel-wayland-0.sock
env -u WAYLAND_DISPLAY PATH="$run/bin:$PATH" WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_LIBINPUT_NO_DEVICES=1 \
  "$UMBRIEL" -c "$UMBRIEL_CONFIG" > "$run/server.log" 2>&1 &
server=$!
trap 'kill -TERM "$server" 2>/dev/null || true' EXIT
for _ in {1..100}; do
  [[ -S $UMBRIEL_SOCKET ]] && break
  sleep 0.05
done

export FILL_COLOR=0xFF202020
"$UMBRIEL_UNMAP_CLIENT" one 600 400 > "$run/one.log" 2>&1 &
await_window one
mkfifo "$run/control"
exec {control}<> "$run/control"
TITLE_AFTER_MAP=custom "$UMBRIEL_UNMAP_CLIENT" two 600 400 < "$run/control" > "$run/two.log" 2>&1 &
await_window two

readonly magenta='r > 0.9 && g < 0.1 && b > 0.9' green='r < 0.1 && g > 0.9 && b < 0.1'
icon_pixels() {
  "$UMBRIEL" settle > /dev/null
  grim "$image"
  "$UMBRIEL_PIXEL_PROBE" "$image" count "$1"
}
expect_icons() {
  local pixels
  for _ in {1..40}; do
    pixels=$(icon_pixels "$1")
    ((pixels == $2 * 48 * 48)) && return
    sleep 0.05
  done
  echo "$3: expected $2 icons, got $pixels pixels"
  exit 1
}

"$UMBRIEL" msg overview-open > /dev/null
expect_icons "$magenta" 0 'icons off'
if [[ -s $lookups ]]; then
  echo "looked up icons that are not shown: $(< "$lookups")"
  exit 1
fi
"$UMBRIEL" msg overview-close > /dev/null

sed -i 's/^shortcuts = false/&\nshow_app_icon = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
expect_icons "$magenta" 2 'icons on'
if (($(wc -l < "$lookups") != 1)); then
  echo "two windows of one application took more than one lookup: $(< "$lookups")"
  exit 1
fi

printf t >&"$control"
await_window custom
expect_icons "$green" 1 'rule icon'
expect_icons "$magenta" 1 'icon without a rule'
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" msg overview-open spread > /dev/null
expect_icons "$green" 1 'rule icon in the spread'
