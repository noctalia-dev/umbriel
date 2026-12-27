#!/usr/bin/env bash
# Overview cards show application icons only when asked to. One run of the lookup
# program serves every card, asking once per application, and a rule that starts to match or an application ID
# that changes while the overview is open replaces its window's icon.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

# The lookup program is found on the compositor's PATH, so the check runs an instance with its own.
readonly run=$UMBRIEL_RUNTIME_DIR/icons
readonly lookups=$run/lookups image=$run/overview.png
mkdir -m 700 "$run" "$run/bin"
touch "$lookups"
cat > "$run/bin/umbriel-app-icon" <<SH
#!/usr/bin/env bash
echo "\$*" >> "$lookups"
while ((\$#)); do
  [[ \$2 == broken* ]] && exit 1
  [[ \$3 == /custom.png || \$2 == renamed ]] && pixel='\000\377\000\377' || pixel='\377\000\377\377'
  for ((i = 0; i < \$1 * \$1; ++i)); do printf "\$pixel"; done
  shift 3
done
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
mkfifo "$run/break"
exec {break}<> "$run/break"
APP_ID=shared APP_ID_AFTER_MAP=broken "$UMBRIEL_UNMAP_CLIENT" one 600 400 < "$run/break" > "$run/one.log" 2>&1 &
await_window one
mkfifo "$run/rename"
exec {rename}<> "$run/rename"
APP_ID=other APP_ID_AFTER_MAP=renamed "$UMBRIEL_UNMAP_CLIENT" three 600 400 < "$run/rename" > "$run/three.log" 2>&1 &
await_window three
mkfifo "$run/control"
exec {control}<> "$run/control"
APP_ID=shared TITLE_AFTER_MAP=custom "$UMBRIEL_UNMAP_CLIENT" two 600 400 < "$run/control" > "$run/two.log" 2>&1 &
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
expect_icons "$magenta" 3 'icons on'
if (($(wc -l < "$lookups") != 1 || $(grep -o 48 "$lookups" | wc -l) != 2)); then
  echo "expected one run asking for two applications: $(< "$lookups")"
  exit 1
fi

printf t >&"$control"
await_window custom
expect_icons "$green" 1 'rule icon'
expect_icons "$magenta" 2 'icons without a rule'
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" msg overview-open spread > /dev/null
expect_icons "$green" 1 'rule icon in the spread'
printf e >&"$rename"
expect_icons "$green" 2 'icon of a changed application ID'

# A failed lookup leaves its card without an icon and does not cost later applications theirs.
printf e >&"$break"
expect_icons "$magenta" 0 'icon of an application whose lookup fails'
"$UMBRIEL" msg overview-close > /dev/null
APP_ID=broken-too "$UMBRIEL_UNMAP_CLIENT" four 600 400 > "$run/four.log" 2>&1 &
await_window four
APP_ID=fresh "$UMBRIEL_UNMAP_CLIENT" five 600 400 > "$run/five.log" 2>&1 &
await_window five
"$UMBRIEL" msg overview-open spread > /dev/null
expect_icons "$magenta" 1 'icon after a failed lookup'
