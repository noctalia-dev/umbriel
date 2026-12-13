#!/usr/bin/env bash
# harness: xwayland=true
# Stray keys and clicks leave the X11 desktop control prompt open and only Escape denies it. With
# input.x11_input_allow, any X11 application emulates input without a prompt.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/eis_lib.sh"

readonly PROMPTED=umbriel-xtest-prompted
readonly ALLOWED=umbriel-xtest-allowed
readonly WINDOW_LOG="$UMBRIEL_RUNTIME_DIR/eis-allow-window.log"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$NATIVE_CLIENT" eis-allow-window > "$WINDOW_LOG" 2>&1 &
eis_wait_window eis-allow-window

eis_start prompted "$PROMPTED"
eis_send prompted 'tap 34'
eis_permission requested "$PROMPTED"
"$UMBRIEL_POINTER_CLIENT" 1280 720 keyboard-only tap 30 > /dev/null
"$UMBRIEL_POINTER_CLIENT" 1280 720 click 272 > /dev/null
if [[ $(events "$UMBRIEL_LOG" ".*input permission denied .*app='$PROMPTED'") -ne 0 ]]; then
  echo "a stray key or click denied desktop control: $(cat "$UMBRIEL_LOG")"
  exit 1
fi
"$UMBRIEL_POINTER_CLIENT" 1280 720 keyboard-only tap 1 > /dev/null
eis_permission denied "$PROMPTED"
eis_stop prompted
if [[ $(events "$WINDOW_LOG" 'keyboard-key code=34 state=pressed') -ne 0 ]]; then
  echo "the denied application's input reached the native window: $(cat "$WINDOW_LOG")"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[input]
x11_input_allow = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
eis_start allowed "$ALLOWED"
eis_send allowed 'tap 31'
await_events "$WINDOW_LOG" 'keyboard-key code=31 state=pressed' 1 "typing with x11_input_allow"
if [[ $(events "$UMBRIEL_LOG" ".*input permission requested .*app='$ALLOWED'") -ne 0 ]]; then
  echo "x11_input_allow still prompted: $(cat "$UMBRIEL_LOG")"
  exit 1
fi
eis_stop allowed

echo "only Escape denies the X11 desktop control prompt, and x11_input_allow skips it"
