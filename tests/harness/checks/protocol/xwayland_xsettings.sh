#!/usr/bin/env bash
# harness: xwayland=native
# harness: xcursor-theme=true
# The desktop can publish before Xwayland starts. Font and icon changes reach live clients, and scale and
# cursor updates preserve them until explicitly cleared.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

readonly SETTINGS_CLIENT="${UMBRIEL_XSETTINGS_CLIENT:-./build-debug/tests/xsettings-client}"
readonly X_CLIENT="${UMBRIEL_XWAYLAND_FOCUS_CLIENT:-./build-debug/tests/xwayland-focus-client}"
readonly X_CONTROL="$UMBRIEL_RUNTIME_DIR/xsettings-control"

if [[ ! -x $SETTINGS_CLIENT || ! -x $X_CLIENT || -z ${DISPLAY:-} ]]; then
  echo "the XSETTINGS helpers or the private DISPLAY are not available"
  exit 1
fi

# The shell can supply both strings before Xwayland has any clients.
"$UMBRIEL" xwayland-settings "Test Sans 11.25" "First" >/dev/null

# A mapped X11 window keeps the lazy Xwayland, and with it the serial, alive between reads.
mkfifo "$X_CONTROL"
exec {x_control_fd}<>"$X_CONTROL"
"$X_CLIENT" xsettings-holder <&"$x_control_fd" > "$UMBRIEL_RUNTIME_DIR/xsettings-holder.log" 2>&1 &

serial=0
last=
# Waits until the settings equal $1, then requires a serial newer than the previous one.
await_settings() {
  local expected=$1
  for _ in $(seq 100); do
    last=$("$SETTINGS_CLIENT" 2>&1) || true
    if [[ ${last#* } == "$expected" && $last == serial=* ]]; then
      local current=${last%% *}
      current=${current#serial=}
      if ((current <= serial)); then
        echo "settings '$expected' arrived without a newer serial than $serial: $last"
        return 1
      fi
      serial=$current
      return 0
    fi
    sleep 0.02
  done
  echo "XSETTINGS never became '$expected', last read: '$last'"
  return 1
}

await_settings "Gdk/UnscaledDPI=98304 Gdk/WindowScalingFactor=1 Gtk/CursorThemeName=umbriel-harness Gtk/CursorThemeSize=24 Gtk/FontName=Test Sans 11.25 Net/IconThemeName=First Xft/DPI=98304"
"$UMBRIEL" xwayland-settings "Next 12" "Second" >/dev/null
await_settings "Gdk/UnscaledDPI=98304 Gdk/WindowScalingFactor=1 Gtk/CursorThemeName=umbriel-harness Gtk/CursorThemeSize=24 Gtk/FontName=Next 12 Net/IconThemeName=Second Xft/DPI=98304"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 2.5
EOF
"$UMBRIEL" msg config-reload > /dev/null
await_settings "Gdk/UnscaledDPI=122880 Gdk/WindowScalingFactor=2 Gtk/CursorThemeName=umbriel-harness Gtk/CursorThemeSize=60 Gtk/FontName=Next 12 Net/IconThemeName=Second Xft/DPI=245760"

sed -i 's/^size = 24$/size = 48/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
await_settings "Gdk/UnscaledDPI=122880 Gdk/WindowScalingFactor=2 Gtk/CursorThemeName=umbriel-harness Gtk/CursorThemeSize=120 Gtk/FontName=Next 12 Net/IconThemeName=Second Xft/DPI=245760"

"$UMBRIEL" xwayland-settings "" "" >/dev/null
await_settings "Gdk/UnscaledDPI=122880 Gdk/WindowScalingFactor=2 Gtk/CursorThemeName=umbriel-harness Gtk/CursorThemeSize=120 Xft/DPI=245760"

echo "XSETTINGS follows desktop appearance, scale and cursor changes"
