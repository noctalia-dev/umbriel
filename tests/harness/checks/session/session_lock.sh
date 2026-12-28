#!/usr/bin/env bash
# An isolated PATH lets this check exercise an absent locker, a stalled process and the real protocol client without
# invoking an installed authenticator. A simultaneous login compositor must not touch the existing session.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly run=$UMBRIEL_RUNTIME_DIR/managed login=$UMBRIEL_RUNTIME_DIR/login
readonly locker=$run/bin/pollen-greeter log=$run/greeter.log states=$run/events.jsonl
mkdir -m 700 "$run" "$login" "$run/bin" "$login/umbriel"
mkfifo "$run/control" "$login/control"
exec {control}<> "$run/control"
exec {login_control}<> "$login/control"
export XDG_RUNTIME_DIR=$run XDG_STATE_HOME=$run/state WAYLAND_DISPLAY=wayland-0 UMBRIEL_SOCKET=$run/umbriel-wayland-0.sock
unset WAYLAND_SOCKET DISPLAY SYSTEMD_EXEC_PID UMBRIEL_DINIT_READY_FD GREETD_SOCK UMBRIEL_GREETER_RECOVERY
readonly -a headless=(env -u WAYLAND_DISPLAY WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_LIBINPUT_NO_DEVICES=1)
printf '\n[keybinds]\n"Mod+Ctrl+L" = "session-lock"\n' >> "$UMBRIEL_CONFIG"
"${headless[@]}" PATH="$run/bin" GREETD_SOCK="$run/greetd" XDG_ACTIVATION_TOKEN=parent LIBEI_SOCKET=parent \
  "$UMBRIEL" -c "$UMBRIEL_CONFIG" > "$run/server.log" 2>&1 &
server=$!
trap 'kill -TERM "$server" 2>/dev/null || true' EXIT
for _ in {1..100}; do
  [[ -S $UMBRIEL_SOCKET ]] && break
  sleep 0.05
done
"$UMBRIEL" subscribe session_lock,overview > "$states" &
await_lines "$states" '.*"unlocked"' 1

if "$UMBRIEL" lock 2> "$run/error"; then
  echo 'a missing locker was accepted'
  exit 1
fi
grep -q 'session lock unavailable' "$run/error"

# The launcher's stdin is Wayland. Move it to fd 3 so the harness lock client can still read its control FIFO.
printf '#!%s\n' "$(command -v bash)" > "$locker"
cat >> "$locker" <<'SH'
set -eu
dir=$XDG_RUNTIME_DIR
[[ $WAYLAND_SOCKET == 0 && -S /proc/self/fd/0 && ! -v DISPLAY && ! -v LIBEI_SOCKET && ! -v XDG_ACTIVATION_TOKEN ]]
if [[ $1 == --login ]]; then
  [[ $GREETD_SOCK == "$dir/greetd" && ! -v WAYLAND_DISPLAY && ! -v UMBRIEL_SOCKET && ! -v FROM_CONFIG ]]
  [[ ! -v UMBRIEL_GREETER_RECOVERY ]]
else
  [[ $1 == --lock && $WAYLAND_DISPLAY == wayland-0 && ! -v GREETD_SOCK ]]
fi
if [[ -f $dir/stall ]]; then
  echo waiting >> "$dir/greeter.log"
  read -r _ || exit 1
fi
echo "$$" > "$dir/pid"
exec 3<&0
export WAYLAND_SOCKET=3
exec "$UMBRIEL_LOCK_CLIENT" --defer-commit < "$dir/control" >> "$dir/greeter.log" 2>&1
SH
if "$UMBRIEL" msg session-lock 2> "$run/error"; then
  echo 'a non-executable locker was accepted'
  exit 1
fi
grep -q 'session lock unavailable' "$run/error"
chmod +x "$locker"
touch "$run/stall"
"$UMBRIEL" msg session-lock
await_lines "$log" 'waiting$' 1
"$UMBRIEL" lock --json | jq -e '. == {id:1,state:"pending",logind:"none"}' > /dev/null
await_lines "$states" '.*"unlocked"' 2
[[ $(events "$log" 'waiting$') == 2 ]]
rm "$run/stall"

"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 > "$run/background.log" 2>&1 &
await_lines "$run/background.log" 'ready$' 1
pixel() {
  "$UMBRIEL" settle > /dev/null
  grim -o HEADLESS-1 "$run/frame.png"
  "$UMBRIEL_PIXEL_PROBE" "$run/frame.png" pixel 32 32
}
background=$(pixel)
[[ $background != '0 0 0' ]]

# A bind, but no buffer, is not secure. Losing the first client here must join the same pending cycle.
"$UMBRIEL_POINTER_CLIENT" 1280 720 keyboard-only mod logo+ctrl tap 38 mod none
await_lines "$log" 'configured$' 1
kill -KILL "$(< "$run/pid")"
await_lines "$log" 'configured$' 2
"$UMBRIEL" lock --json | jq -e '. == {id:2,state:"pending",logind:"none"}' > /dev/null
echo commit >&"$control"
await_lines "$log" 'locked$' 1
"$UMBRIEL" subscribe session_lock > "$run/reconnected" &
await_lines "$run/reconnected" '.*"locked"' 1

# Hold the recovery process before its lock request so a competing connection has an unambiguous chance to bind.
touch "$run/stall"
kill -KILL "$(< "$run/pid")"
await_lines "$log" 'waiting$' 3
"$UMBRIEL_LOCK_CLIENT" < /dev/null > "$run/competitor" 2>&1 || true
grep -qx finished "$run/competitor"
[[ $(pixel) == '0 0 0' ]]
"$UMBRIEL" lock --json | jq -e '. == {id:2,state:"locked",logind:"none"}' > /dev/null
rm "$run/stall"
# Let the desktop locker recover while the independent login host runs.
echo commit >&"$control"

cat > "$login/umbriel/config.toml" <<EOF
[general]
autostart = ["touch $login/autostart"]
[environment]
FROM_CONFIG = "yes"
EOF
readonly -a host=("${headless[@]}" XDG_RUNTIME_DIR="$login" XDG_CONFIG_HOME="$login" GREETD_SOCK="$login/greetd"
  XDG_ACTIVATION_TOKEN=parent LIBEI_SOCKET=parent "$UMBRIEL")
for option in -s -c --overrides; do
  if "${host[@]}" --greeter "$locker" "$option" ignored; then
    echo "--greeter accepted $option"
    exit 1
  fi
done
if "${host[@]}" --greeter pollen-greeter || "${headless[@]}" "$UMBRIEL" --greeter "$locker"; then
  echo 'accepted a relative login program or missing GREETD_SOCK'
  exit 1
fi
# greetd connects both standard streams to its VT. Exercise the private host with a real terminal.
python3 - "${host[@]}" --greeter "$locker" > "$login/tty.log" <<'PYTHON' &
import os
import pty
import sys

sys.exit(os.waitstatus_to_exitcode(pty.spawn(sys.argv[1:])))
PYTHON
login_server=$!
await_lines "$login/greeter.log" 'configured$' 1
echo commit >&"$login_control"
await_lines "$login/greeter.log" 'locked$' 1
[[ ! -e $login/autostart && ! -e $login/wayland-0 && ! -e $login/umbriel-wayland-0.sock ]]
kill -TERM "$(< "$login/pid")"
wait "$login_server"
if [[ -s $login/tty.log ]]; then
  echo 'login compositor wrote to the terminal'
  cat "$login/tty.log"
  exit 1
fi

# The native manager signals completion explicitly. Losing just the prompt must keep its host alive.
UMBRIEL_GREETER_RECOVERY=1 "${host[@]}" --greeter "$locker" > "$login/managed.log" 2>&1 &
login_server=$!
trap 'kill -TERM "$login_server" "$server" 2>/dev/null || true' EXIT
# Drop two consecutive prompts before either commits a surface, then recover on the same host.
for attempt in 2 3; do
  await_lines "$login/greeter.log" 'configured$' "$attempt"
  kill -KILL "$(< "$login/pid")"
done
await_lines "$login/greeter.log" 'configured$' 4
echo commit >&"$login_control"
await_lines "$login/greeter.log" 'locked$' 2
old_login=$(< "$login/pid")
kill -KILL "$old_login"
await_lines "$login/greeter.log" 'configured$' 5
[[ $(< "$login/pid") != "$old_login" ]]
echo commit >&"$login_control"
await_lines "$login/greeter.log" 'locked$' 3
echo unlock >&"$login_control"
wait "$login_server"
trap 'kill -TERM "$server" 2>/dev/null || true' EXIT
await_lines "$log" 'configured$' 3
await_lines "$log" 'locked$' 2
"$UMBRIEL" lock --json | jq -e '. == {id:2,state:"locked",logind:"none"}' > /dev/null

echo unlock >&"$control"
await_lines "$log" 'unlocked$' 1
await_lines "$states" '.*"unlocked"' 3
[[ $(pixel) == "$background" ]]
"$UMBRIEL" msg overview-open
await_lines "$states" '.*"open":true' 1
jq -e -s 'map(select(.event == "session_lock").data) |
  all(.logind == "none") and (map([.id,.state]) == [[0,"unlocked"],[1,"pending"],[1,"unlocked"],
  [2,"pending"],[2,"locked"],[2,"unlocked"]])' "$states" > /dev/null
kill -TERM "$server"
wait "$server"
trap - EXIT
echo 'managed recovery retained exclusive ownership and confirmed state; private login exited independently'
