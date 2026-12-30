#!/usr/bin/env bash
# Unplugging a captured keyboard or pointer ends the capture and disarms its session, so input that is left stays local.
# An emulated pointer is never captured, so one that goes away changes nothing.
# Only backend devices are captured, so this runs the compositor that has them in place of the harness instance.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

# A socket path is limited to 108 bytes, so keep the root short.
ROOT=$(mktemp -d /tmp/umc.XXXXXXXX)
SERVER_PID=
cleanup() {
  [[ -n $SERVER_PID ]] && kill -KILL "$SERVER_PID" 2> /dev/null || true
  rm -rf "$ROOT"
}
trap cleanup EXIT
readonly SERVER_LOG=$ROOT/compositor.log
readonly LOG=$ROOT/capture.log
cat > "$ROOT/config.toml" <<'CONFIG'
[general]
xwayland = false
show_cheatsheet = false
autostart = []
CONFIG

mkfifo "$ROOT/physical" "$ROOT/control"
exec {physical_fd}<> "$ROOT/physical" {control_fd}<> "$ROOT/control"
physical() { printf '%s\n' "$@" >&"$physical_fd"; }
send() { printf '%s\n' "$@" >&"$control_fd"; }

env -u WAYLAND_DISPLAY -u DISPLAY -u DBUS_SESSION_BUS_ADDRESS \
  XDG_RUNTIME_DIR="$ROOT" XDG_STATE_HOME="$ROOT/state" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
  WLR_HEADLESS_OUTPUTS=1 "$UMBRIEL_INPUT_CAPTURE_COMPOSITOR" "$ROOT/config.toml" <&"$physical_fd" > "$SERVER_LOG" 2>&1 &
SERVER_PID=$!
await_events "$SERVER_LOG" 'ready display=' 1
display=$(sed -n 's/^ready display=\([^ ]*\).*/\1/p' "$SERVER_LOG")
XDG_RUNTIME_DIR="$ROOT" WAYLAND_DISPLAY="$display" "$UMBRIEL_INPUT_CAPTURE_CLIENT" <&"$control_fd" > "$LOG" 2>&1 &
await_events "$LOG" ready 1

# The last status the compositor printed, asked for now.
status() {
  local before
  before=$(events "$SERVER_LOG" 'status ')
  physical status
  await_events "$SERVER_LOG" 'status ' "$((before + 1))"
  STATUS=$(grep '^status ' "$SERVER_LOG" | tail -1)
}

send start
for _ in $(seq 100); do
  status
  [[ $STATUS == *confirmation=1* ]] && break
  sleep 0.025
done
physical 'tap 28'
await_events "$LOG" 'started .*status=0' 1
send zones
await_events "$LOG" 'zones ' 1
read -r width height < <(sed -n 's/^zone .*width=\([0-9]*\) height=\([0-9]*\)$/\1 \2/p' "$LOG")
send "barrier 1 $width 0 $width $((height - 1))" connect
await_events "$LOG" 'barriers .*status=0' 1
await_events "$LOG" ei-device-ready 2

# Starts capture number $1 with a button held.
capture() {
  local results
  results=$(events "$LOG" 'result .*status=0')
  send enable
  await_events "$LOG" 'result .*status=0' "$((results + 1))"
  physical "at $((width - 1)) $((height / 2))" 'move 20 0' 'button 272 1'
  await_events "$LOG" activated "$1"
  await_events "$LOG" 'ei-button code=272 state=pressed' "$1"
}
# Expects that unplugging $1 ended capture number $2.
expect_ended() {
  await_events "$LOG" deactivated "$2" "the $1's removal"
  await_events "$LOG" disabled "$2" "the $1's removal"
  await_events "$LOG" 'ei-button code=272 state=released' "$2" "the $1's removal"
  status
  if [[ $STATUS != *active=0* ]]; then
    echo "the capture outlived the $1: $STATUS"
    exit 1
  fi
}

capture 1
physical 'unplug keyboard'
expect_ended keyboard 1
physical 'button 272 0'

capture 2
physical plug-emulator 'unplug emulator'
status
if [[ $STATUS != *active=1* ]] \
  || (($(events "$LOG" deactivated) != 1 || $(events "$LOG" 'ei-button code=272 state=released') != 1)); then
  echo "removing an emulated pointer ended the capture: $STATUS"
  exit 1
fi
physical 'unplug pointer'
expect_ended pointer 2

physical quit
wait "$SERVER_PID" || { echo "the compositor failed: $(cat "$SERVER_LOG")"; exit 1; }
SERVER_PID=
echo "unplugging a captured keyboard or pointer ended the capture"
