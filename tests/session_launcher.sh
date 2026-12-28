#!/usr/bin/env bash
set -euo pipefail

readonly SOURCE_LAUNCHER=${1:?usage: session_launcher.sh <start-umbriel>}
readonly TEST_DIR=$(mktemp -d)
lifecycle_launcher_pid=
lifecycle_state=
cleanup_test() {
  if [[ -n $lifecycle_launcher_pid ]]; then
    kill -KILL "$lifecycle_launcher_pid" 2>/dev/null || true
    wait "$lifecycle_launcher_pid" 2>/dev/null || true
  fi
  if [[ -n $lifecycle_state && -f $lifecycle_state/client-live ]]; then
    kill -KILL "$(< "$lifecycle_state/client-pid")" 2>/dev/null || true
  fi
  rm -rf "$TEST_DIR"
}
trap cleanup_test EXIT

readonly TEST_HOME="$TEST_DIR/home"
readonly TEST_BIN="$TEST_DIR/bin"
readonly PROFILE_BIN="$TEST_DIR/profile-bin"
readonly PROFILE_TRACE="$TEST_DIR/profile-trace"
readonly PROFILE_EXEC_TRACE="$TEST_DIR/profile-exec-trace"
readonly IMPORT_TRACE="$TEST_DIR/import-trace"
readonly SERVICE_ENV="$TEST_DIR/service-environment"
readonly SERVICE_PATH="$TEST_DIR/service-path"
readonly MANAGER_PATH='/environment.d/bin:/usr/bin'
readonly EXPECTED_LOGIN_PATH="$PROFILE_BIN:$TEST_BIN:$PATH"
readonly SERVICE_SESSION_ENV="$TEST_DIR/service-session-environment"
readonly DBUS_ENV="$TEST_DIR/dbus-environment"
readonly DBUS_IMPORT_TRACE="$TEST_DIR/dbus-import-trace"
readonly DIRECT_ENV="$TEST_DIR/direct-environment"
readonly DIRECT_ARGUMENTS="$TEST_DIR/direct-arguments"
readonly DIRECT_SESSION_ENV="$TEST_DIR/direct-session-environment"
readonly NESTED_ENV="$TEST_DIR/nested-environment"
readonly NESTED_ARGUMENTS="$TEST_DIR/nested-arguments"
readonly NESTED_SESSION_ENV="$TEST_DIR/nested-session-environment"
readonly EXTERNAL_ENV="$TEST_DIR/external-environment"
readonly EXTERNAL_ARGUMENTS="$TEST_DIR/external-arguments"
readonly EXTERNAL_SESSION_ENV="$TEST_DIR/external-session-environment"
readonly LAUNCHER="$TEST_DIR/start-umbriel"
readonly NAMED_LAUNCHER="$TEST_DIR/start-umbriel-desktop"
readonly RUNNER="$TEST_DIR/desktop runner"
readonly DIRECT_TARGET="$TEST_DIR/direct-target"
readonly INJECTION_MARKER="$TEST_DIR/injected"
readonly DRS_INJECTION_MARKER="$TEST_DIR/drs-injected"
readonly DANGEROUS_ARGUMENT="\$(touch '$INJECTION_MARKER')"

mkdir -p "$TEST_HOME" "$TEST_BIN" "$PROFILE_BIN"
sed 's|/etc/shells|"$HOME/shells"|g' "$SOURCE_LAUNCHER" > "$LAUNCHER"
chmod 700 "$LAUNCHER"
ln -s start-umbriel "$NAMED_LAUNCHER"

cat > "$RUNNER" <<'EOF'
#!/bin/sh
set -eu
[ "$#" -eq 2 ] && [ "$2" = /bin/sh ] || exit 1
[ "$UMBRIEL_DESKTOP_ID" = sample ] && [ "$UMBRIEL_DEFAULT_CONFIG" = '/test data/umbriel/config.toml' ] || exit 1
[ -z "${UMBRIEL_DESKTOP_CONFIG+x}" ] || exit 1
printf '%s\n' "$1" "$$" "${UMBRIEL_LOGIN_PROFILE_MARKER:-missing}" "${WAYLAND_DISPLAY:-unset}" > "$HOME/runner"
EOF
chmod 700 "$RUNNER"

login_shell=$BASH
printf '%s\n' "$login_shell" > "$TEST_HOME/shells"

cat > "$TEST_HOME/.bash_profile" <<'EOF'
printf 'profile\n' >> "$UMBRIEL_TEST_PROFILE_TRACE"
export UMBRIEL_LOGIN_PROFILE_MARKER='from login profile'
export PATH="$UMBRIEL_TEST_PROFILE_BIN:$UMBRIEL_TEST_BIN:$UMBRIEL_TEST_HOST_PATH"
export DISPLAY=:from-login-profile
export WAYLAND_DISPLAY=profile-wayland
export WAYLAND_SOCKET=42
export UMBRIEL_SOCKET=profile-umbriel
export XDG_CURRENT_DESKTOP=profile-current
export XDG_SESSION_DESKTOP=profile-session
export XDG_SESSION_TYPE=profile-type
EOF

cat > "$PROFILE_BIN/umbriel-session-profile-path-probe" <<'EOF'
#!/bin/sh
printf 'launched\n' > "$UMBRIEL_TEST_PROFILE_EXEC_TRACE"
EOF

cat > "$TEST_BIN/systemctl" <<'EOF'
#!/bin/sh
if [ "${2:-}" = "show-environment" ]; then
  [ "${UMBRIEL_TEST_SYSTEMD_AVAILABLE:-true}" = true ]
  exit $?
fi
if [ "${2:-}" = "import-environment" ]; then
  printf '%s\n' "$@" > "$UMBRIEL_TEST_IMPORT_TRACE"
  service_path=$UMBRIEL_TEST_MANAGER_PATH
  for name in "$@"; do
    if [ "$name" = PATH ]; then
      service_path=$PATH
      break
    fi
  done
  printf '%s\n' "$service_path" > "$UMBRIEL_TEST_SERVICE_PATH"
  exit 0
fi
if [ "${3:-}" = "start" ] && [ "${4:-}" = "umbriel.service" ]; then
  printf '%s\n' "${UMBRIEL_LOGIN_PROFILE_MARKER:-missing}" > "$UMBRIEL_TEST_SERVICE_ENV"
  {
    printf 'WAYLAND_DISPLAY=%s\n' "${WAYLAND_DISPLAY-unset}"
    printf 'WAYLAND_SOCKET=%s\n' "${WAYLAND_SOCKET-unset}"
    printf 'DISPLAY=%s\n' "${DISPLAY-unset}"
    printf 'UMBRIEL_SOCKET=%s\n' "${UMBRIEL_SOCKET-unset}"
    printf 'XDG_CURRENT_DESKTOP=%s\n' "${XDG_CURRENT_DESKTOP-unset}"
    printf 'XDG_SESSION_DESKTOP=%s\n' "${XDG_SESSION_DESKTOP-unset}"
    printf 'XDG_SESSION_TYPE=%s\n' "${XDG_SESSION_TYPE-unset}"
  } > "$UMBRIEL_TEST_SERVICE_SESSION_ENV"
  IFS= read -r service_path < "$UMBRIEL_TEST_SERVICE_PATH"
  (
    export PATH="$service_path"
    umbriel-session-profile-path-probe
  ) 2>/dev/null || :
  exit 0
fi
exit 0
EOF

cat > "$TEST_BIN/dbus-update-activation-environment" <<'EOF'
#!/bin/sh
printf '%s\n' "$@" > "$UMBRIEL_TEST_DBUS_IMPORT_TRACE"
printf '%s\n' "${UMBRIEL_LOGIN_PROFILE_MARKER:-missing}" > "$UMBRIEL_TEST_DBUS_ENV"
EOF

cat > "$TEST_BIN/dinitctl" <<'EOF'
#!/bin/sh
exit 1
EOF

cat > "$DIRECT_TARGET" <<'EOF'
#!/bin/sh
[ -z "${UMBRIEL_DESKTOP_ID+x}${UMBRIEL_DEFAULT_CONFIG+x}${UMBRIEL_DESKTOP_CONFIG+x}" ] || exit 1
printf '%s\n' "${UMBRIEL_LOGIN_PROFILE_MARKER:-missing}" > "$UMBRIEL_TEST_DIRECT_ENV"
printf '%s\n' "$@" > "$UMBRIEL_TEST_DIRECT_ARGUMENTS"
{
  printf 'WAYLAND_DISPLAY=%s\n' "${WAYLAND_DISPLAY-unset}"
  printf 'WAYLAND_SOCKET=%s\n' "${WAYLAND_SOCKET-unset}"
  printf 'DISPLAY=%s\n' "${DISPLAY-unset}"
  printf 'UMBRIEL_SOCKET=%s\n' "${UMBRIEL_SOCKET-unset}"
  printf 'XDG_CURRENT_DESKTOP=%s\n' "${XDG_CURRENT_DESKTOP-unset}"
  printf 'XDG_SESSION_DESKTOP=%s\n' "${XDG_SESSION_DESKTOP-unset}"
  printf 'XDG_SESSION_TYPE=%s\n' "${XDG_SESSION_TYPE-unset}"
} > "$UMBRIEL_TEST_SESSION_ENV"
EOF

chmod 700 "$TEST_BIN/systemctl" "$TEST_BIN/dinitctl" "$TEST_BIN/dbus-update-activation-environment" \
  "$PROFILE_BIN/umbriel-session-profile-path-probe"

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-umbriel-test}" \
  LOGNAME="${LOGNAME:-umbriel-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  UMBRIEL_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  UMBRIEL_TEST_IMPORT_TRACE="$IMPORT_TRACE" \
  UMBRIEL_TEST_SERVICE_ENV="$SERVICE_ENV" \
  UMBRIEL_TEST_SERVICE_PATH="$SERVICE_PATH" \
  UMBRIEL_TEST_SERVICE_SESSION_ENV="$SERVICE_SESSION_ENV" \
  UMBRIEL_TEST_DBUS_ENV="$DBUS_ENV" \
  UMBRIEL_TEST_DBUS_IMPORT_TRACE="$DBUS_IMPORT_TRACE" \
  UMBRIEL_TEST_PROFILE_BIN="$PROFILE_BIN" \
  UMBRIEL_TEST_PROFILE_EXEC_TRACE="$PROFILE_EXEC_TRACE" \
  UMBRIEL_TEST_BIN="$TEST_BIN" \
  UMBRIEL_TEST_HOST_PATH="$PATH" \
  UMBRIEL_TEST_MANAGER_PATH="$MANAGER_PATH" \
  UMBRIEL_TEST_SYSTEMD_AVAILABLE=true \
  drs="touch $DRS_INJECTION_MARKER" \
  "$LAUNCHER" plain "two words" 'semi;colon' "quote'and\"double"

if [[ ! -f $PROFILE_TRACE || $(< "$PROFILE_TRACE") != profile ]]; then
  echo "login profile did not run exactly once"
  exit 1
fi
if ! grep -Fxq UMBRIEL_LOGIN_PROFILE_MARKER "$IMPORT_TRACE"; then
  echo "profile variable was not included in the systemd environment import"
  exit 1
fi
if [[ $(< "$SERVICE_ENV") != 'from login profile' ]]; then
  echo "profile variable did not reach the compositor service"
  exit 1
fi
if [[ ! -f $PROFILE_EXEC_TRACE || $(< "$PROFILE_EXEC_TRACE") != launched ]]; then
  echo "compositor service could not launch an executable from the login profile PATH"
  exit 1
fi
if ! grep -Fxq PATH "$IMPORT_TRACE"; then
  echo "login PATH was not included in the systemd environment import"
  exit 1
fi
if [[ $(< "$SERVICE_PATH") != "$EXPECTED_LOGIN_PATH" ]]; then
  echo "login PATH did not reach the compositor service"
  exit 1
fi
if [[ $(< "$DBUS_ENV") != 'from login profile' ]]; then
  echo "profile variable did not reach D-Bus activation"
  exit 1
fi
if grep -Fxq -- --all "$DBUS_IMPORT_TRACE"; then
  echo "the full login environment was imported into D-Bus without filtering"
  exit 1
fi
if ! grep -Fxq PATH "$DBUS_IMPORT_TRACE"; then
  echo "login PATH was not included in the D-Bus environment import"
  exit 1
fi
if ! grep -Fxq UMBRIEL_LOGIN_PROFILE_MARKER "$DBUS_IMPORT_TRACE"; then
  echo "profile variable was not included in the D-Bus environment import"
  exit 1
fi
if grep -Fxq SHLVL "$IMPORT_TRACE" "$DBUS_IMPORT_TRACE"; then
  echo "the session inherited the launcher's shell level (SHLVL)"
  exit 1
fi
cat > "$TEST_DIR/expected-native-session-environment" <<'EOF'
WAYLAND_DISPLAY=unset
WAYLAND_SOCKET=unset
DISPLAY=unset
UMBRIEL_SOCKET=unset
XDG_CURRENT_DESKTOP=unset
XDG_SESSION_DESKTOP=unset
XDG_SESSION_TYPE=unset
EOF
if ! diff -u "$TEST_DIR/expected-native-session-environment" "$SERVICE_SESSION_ENV"; then
  echo "profile graphical variables reached the compositor service"
  exit 1
fi

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-umbriel-test}" \
  LOGNAME="${LOGNAME:-umbriel-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  UMBRIEL_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  UMBRIEL_TEST_DIRECT_ENV="$DIRECT_ENV" \
  UMBRIEL_TEST_DIRECT_ARGUMENTS="$DIRECT_ARGUMENTS" \
  UMBRIEL_TEST_SESSION_ENV="$DIRECT_SESSION_ENV" \
  UMBRIEL_TEST_PROFILE_BIN="$PROFILE_BIN" \
  UMBRIEL_TEST_BIN="$TEST_BIN" \
  UMBRIEL_TEST_HOST_PATH="$PATH" \
  UMBRIEL_TEST_SYSTEMD_AVAILABLE=false \
  drs="touch $DRS_INJECTION_MARKER" \
  "$LAUNCHER" "$DIRECT_TARGET" plain "two words" 'semi;colon' "quote'and\"double" "$DANGEROUS_ARGUMENT"

if [[ $(wc -l < "$PROFILE_TRACE") -ne 2 ]]; then
  echo "login profile did not run exactly once for each native launch"
  exit 1
fi
if [[ $(< "$DIRECT_ENV") != 'from login profile' ]]; then
  echo "profile variable did not reach the direct compositor fallback"
  exit 1
fi
printf '%s\n' plain "two words" 'semi;colon' "quote'and\"double" "$DANGEROUS_ARGUMENT" > "$TEST_DIR/expected-arguments"
if ! diff -u "$TEST_DIR/expected-arguments" "$DIRECT_ARGUMENTS"; then
  echo "login shell re-entry changed launcher arguments"
  exit 1
fi
if [[ -e $INJECTION_MARKER ]]; then
  echo "a launcher argument was evaluated as shell input"
  exit 1
fi
if ! diff -u "$TEST_DIR/expected-native-session-environment" "$DIRECT_SESSION_ENV"; then
  echo "profile graphical variables reached the direct compositor fallback"
  exit 1
fi

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-umbriel-test}" \
  LOGNAME="${LOGNAME:-umbriel-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  WAYLAND_DISPLAY=wayland-test \
  UMBRIEL_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  UMBRIEL_DESKTOP_ID=stale UMBRIEL_DEFAULT_CONFIG=stale UMBRIEL_DESKTOP_CONFIG=stale \
  UMBRIEL_TEST_DIRECT_ENV="$NESTED_ENV" \
  UMBRIEL_TEST_DIRECT_ARGUMENTS="$NESTED_ARGUMENTS" \
  UMBRIEL_TEST_SESSION_ENV="$NESTED_SESSION_ENV" \
  UMBRIEL_TEST_BIN="$TEST_BIN" \
  UMBRIEL_TEST_HOST_PATH="$PATH" \
  UMBRIEL_TEST_SYSTEMD_AVAILABLE=false \
  drs="touch $DRS_INJECTION_MARKER" \
  "$LAUNCHER" "$DIRECT_TARGET" nested

if [[ $(wc -l < "$PROFILE_TRACE") -ne 2 ]]; then
  echo "nested launch unexpectedly loaded the login profile"
  exit 1
fi
if [[ $(< "$NESTED_ENV") != missing ]]; then
  echo "nested launch inherited the native login profile marker"
  exit 1
fi
if [[ $(< "$NESTED_ARGUMENTS") != nested ]]; then
  echo "nested launcher arguments changed"
  exit 1
fi
if ! grep -Fxq 'WAYLAND_DISPLAY=wayland-test' "$NESTED_SESSION_ENV"; then
  echo "nested launch lost its parent Wayland display"
  exit 1
fi

env -i \
  HOME="$TEST_HOME" \
  SHELL="$login_shell" \
  USER="${USER:-umbriel-test}" \
  LOGNAME="${LOGNAME:-umbriel-test}" \
  PATH="$TEST_BIN:$PATH" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  MANAGERPID=1 \
  UMBRIEL_TEST_PROFILE_TRACE="$PROFILE_TRACE" \
  UMBRIEL_TEST_DIRECT_ENV="$EXTERNAL_ENV" \
  UMBRIEL_TEST_DIRECT_ARGUMENTS="$EXTERNAL_ARGUMENTS" \
  UMBRIEL_TEST_SESSION_ENV="$EXTERNAL_SESSION_ENV" \
  UMBRIEL_TEST_BIN="$TEST_BIN" \
  UMBRIEL_TEST_HOST_PATH="$PATH" \
  UMBRIEL_TEST_SYSTEMD_AVAILABLE=false \
  drs="touch $DRS_INJECTION_MARKER" \
  /bin/sh -c 'SYSTEMD_EXEC_PID=$$; export SYSTEMD_EXEC_PID; exec "$@"' \
    sh "$LAUNCHER" "$DIRECT_TARGET" external

if [[ $(wc -l < "$PROFILE_TRACE") -ne 2 ]]; then
  echo "externally managed launch unexpectedly loaded the login profile"
  exit 1
fi
if [[ $(< "$EXTERNAL_ENV") != missing || $(< "$EXTERNAL_ARGUMENTS") != external ]]; then
  echo "externally managed launch did not execute directly"
  exit 1
fi
if [[ -e $DRS_INJECTION_MARKER ]]; then
  echo "launcher used an inherited internal command variable"
  exit 1
fi

named_environment=(
  HOME="$TEST_HOME" SHELL="$login_shell" PATH="$TEST_BIN:$PATH"
  UMBRIEL_TEST_BIN="$TEST_BIN" UMBRIEL_TEST_PROFILE_BIN="$PROFILE_BIN" UMBRIEL_TEST_HOST_PATH="$PATH"
  UMBRIEL_TEST_PROFILE_TRACE="$PROFILE_TRACE" UMBRIEL_TEST_SYSTEMD_AVAILABLE=false
  UMBRIEL_DESKTOP_ID=stale UMBRIEL_DEFAULT_CONFIG=stale UMBRIEL_DESKTOP_CONFIG=stale
)
run_named() {
  env -i "${named_environment[@]}" "$@" "$NAMED_LAUNCHER" sample "$RUNNER" &
  local pid=$!
  wait "$pid"
  mapfile -t observed < "$TEST_HOME/runner"
  [[ ${observed[1]} == "$pid" ]]
}

run_named DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus"
[[ ${observed[0]} == direct && ${observed[2]} == 'from login profile' && ${observed[3]} == unset ]]
run_named DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" WAYLAND_DISPLAY=parent
[[ ${observed[0]} == direct && ${observed[2]} == missing && ${observed[3]} == parent ]]
run_named DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" UMBRIEL_DINIT_READY_FD=3
[[ ${observed[0]} == dinit && ${observed[2]} == missing ]]
run_named MANAGERPID=1 /bin/sh -c 'export SYSTEMD_EXEC_PID=$$; exec "$@"' sh
[[ ${observed[0]} == systemd && ${observed[2]} == missing ]]
[[ $(wc -l < "$PROFILE_TRACE") -eq 3 ]]
# A system service has no user manager, so it takes the native login path.
run_named DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
  /bin/sh -c 'export SYSTEMD_EXEC_PID=$$; exec "$@"' sh
[[ ${observed[0]} == direct && ${observed[2]} == 'from login profile' ]]
[[ $(wc -l < "$PROFILE_TRACE") -eq 4 ]]

echo "native session launcher imports the login profile environment"

{
  printf '#!%s\n' "$BASH"
  cat <<'EOF'
set -eu
state=$UMBRIEL_TEST_STATE
case "${2:-}" in
  show-environment) exit 0 ;;
  unset-environment) printf 'unset\n' >> "$state/trace"; exit 0 ;;
esac
if [[ ${2:-} == list-units ]]; then
  if [[ -f $state/active ]]; then echo 'umbriel.service loaded active running'; fi
  exit 0
fi
# Bash defers a trap for a signal that lands just before read blocks, so wake up regularly to run it.
read_gate() {
  until IFS= read -r -t 0.1 "$1" <&3; do :; done
}
if [[ ${2:-} == --wait && ${3:-} == start ]]; then
  printf '%s\n' "$4" > "$state/unit"
  trap 'rm -f "$state/client-live"; : > "$state/client-stopped"' EXIT
  trap 'trap "" HUP INT TERM; exit 143' TERM
  trap 'trap "" HUP INT TERM; exit 129' HUP
  exec 3<> "$state/gate"
  printf '%s\n' "$$" > "$state/client-pid"
  : > "$state/client-live"
  : > "$state/entered"
  if [[ ${UMBRIEL_TEST_HOLD_START:-false} == true ]]; then
    read_gate release
  fi
  : > "$state/active"
  : > "$state/started"
  read_gate status
  rm -f "$state/active"
  exit "$status"
fi
if [[ ${2:-} == start && ${4:-} == umbriel-shutdown.target ]]; then
  if [[ -f $state/client-pid ]] && kill -0 "$(< "$state/client-pid")" 2>/dev/null; then
    : > "$state/shutdown-before-client-exit"
  fi
  printf 'shutdown\n' >> "$state/trace"
  rm -f "$state/active"
fi
EOF
} > "$TEST_BIN/systemctl"
cat > "$TEST_BIN/dbus-update-activation-environment" <<'EOF'
#!/bin/sh
exit 0
EOF

wait_for_file() {
  local path=$1
  for ((attempt = 0; attempt < 500; attempt++)); do
    [[ -f $path ]] && return 0
    sleep 0.01
  done
  echo "session launcher did not reach $path"
  return 1
}

start_session() {
  lifecycle_state=$1
  local command=("$LAUNCHER")
  if [[ ${3:-} == named ]]; then command=("$NAMED_LAUNCHER" sample "$RUNNER"); fi
  mkdir -p "$lifecycle_state"
  mkfifo "$lifecycle_state/gate"
  exec {lifecycle_gate}<> "$lifecycle_state/gate"
  env -i \
    HOME="$TEST_HOME" \
    PATH="$TEST_BIN:$PATH" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=$TEST_DIR/nonexistent-bus" \
    UMBRIEL_LOGIN_REENTRY=1 \
    UMBRIEL_TEST_STATE="$lifecycle_state" \
    UMBRIEL_TEST_HOLD_START="${2:-false}" \
    "${command[@]}" > "$lifecycle_state/output" 2>&1 &
  lifecycle_launcher_pid=$!
}

finish_session() {
  local expected_status=$1
  for ((attempt = 0; attempt < 500; attempt++)); do
    if ! kill -0 "$lifecycle_launcher_pid" 2>/dev/null; then
      break
    fi
    sleep 0.01
  done
  if kill -0 "$lifecycle_launcher_pid" 2>/dev/null; then
    echo "session launcher did not exit after teardown: $lifecycle_state"
    cat "$lifecycle_state/output"
    return 1
  fi
  local status=0
  wait "$lifecycle_launcher_pid" || status=$?
  lifecycle_launcher_pid=
  exec {lifecycle_gate}>&-
  if [[ $status -ne $expected_status ]]; then
    echo "session launcher exited with $status instead of $expected_status: $lifecycle_state"
    cat "$lifecycle_state/output"
    return 1
  fi
}

assert_session_cleanup() {
  if [[ -e $lifecycle_state/active || -e $lifecycle_state/client-live ||
        -e $lifecycle_state/shutdown-before-client-exit ||
        ! -f $lifecycle_state/client-stopped ]]; then
    echo "session teardown left the service or wait client running: $lifecycle_state"
    for marker in active client-live shutdown-before-client-exit; do
      [[ ! -e $lifecycle_state/$marker ]] || echo "remaining marker: $marker"
    done
    [[ -f $lifecycle_state/client-stopped ]] || echo "wait client did not finish its exit handler"
    return 1
  fi
  if [[ $(grep -c '^shutdown$' "$lifecycle_state/trace") -ne 1 ||
        $(tail -n 2 "$lifecycle_state/trace") != $'shutdown\nunset' ]]; then
    echo "session teardown did not shut down once before clearing the environment: $lifecycle_state"
    cat "$lifecycle_state/trace"
    return 1
  fi
}

for status in 0 23; do
  start_session "$TEST_DIR/lifecycle-status-$status"
  wait_for_file "$lifecycle_state/started"
  printf '%s\n' "$status" >& "$lifecycle_gate"
  finish_session "$status"
  assert_session_cleanup
done

for signal in TERM HUP; do
  start_session "$TEST_DIR/lifecycle-$signal"
  wait_for_file "$lifecycle_state/started"
  kill -s "$signal" "$lifecycle_launcher_pid"
  if [[ $signal == TERM ]]; then
    finish_session 143
  else
    finish_session 129
  fi
  assert_session_cleanup
done

rm -f "$lifecycle_state/gate" "$lifecycle_state/entered" "$lifecycle_state/started" \
  "$lifecycle_state/client-pid" "$lifecycle_state/client-stopped" "$lifecycle_state/trace"
start_session "$lifecycle_state"
wait_for_file "$lifecycle_state/started"
printf '0\n' >& "$lifecycle_gate"
finish_session 0
assert_session_cleanup

start_session "$TEST_DIR/lifecycle-scope"
wait_for_file "$lifecycle_state/started"
kill -TERM "$lifecycle_launcher_pid" "$(< "$lifecycle_state/client-pid")"
finish_session 143
assert_session_cleanup

start_session "$TEST_DIR/lifecycle-named" false named
wait_for_file "$lifecycle_state/started"
[[ $(< "$lifecycle_state/unit") == umbriel@sample.service ]]
printf '23\n' >& "$lifecycle_gate"
finish_session 23
assert_session_cleanup

start_session "$TEST_DIR/lifecycle-pending" true named
wait_for_file "$lifecycle_state/entered"
kill -TERM "$lifecycle_launcher_pid"
finish_session 143
assert_session_cleanup

mkdir -p "$TEST_DIR/lifecycle-existing"
: > "$TEST_DIR/lifecycle-existing/active"
start_session "$TEST_DIR/lifecycle-existing"
finish_session 1
if [[ ! -f $lifecycle_state/active || -e $lifecycle_state/trace || -e $lifecycle_state/entered ]]; then
  echo "rejected launcher disturbed an existing session"
  exit 1
fi

echo "managed session launcher cleans up normal exits and interrupted startup or waits"
