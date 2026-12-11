#!/usr/bin/env bash
# Shared TTY/systemd startup. Call with the exact prototype service command.
# The caller supplies die() and validates its binary/config before entering.
umbriel_require_tty() {
[[ -z "${WAYLAND_DISPLAY:-}${WAYLAND_SOCKET:-}${DISPLAY:-}" ]] ||
  die "Log out of the graphical session, log in on a TTY, then run this launcher."
case "$(tty)" in
  /dev/tty[0-9]*) ;;
  *) die "Run this launcher from a local Linux TTY (for example Ctrl+Alt+F3)." ;;
esac
[[ -n "${XDG_RUNTIME_DIR:-}" ]] || die 'XDG_RUNTIME_DIR is missing; use a normal user TTY login.'
systemctl --user show-environment >/dev/null || die 'The systemd user manager is unavailable.'
for unit in umbriel.service graphical-session.target; do
  state=$(systemctl --user show "$unit" -p ActiveState --value)
  case "$state" in
    inactive|failed) ;;
    *) die "$unit is $state; log out of the existing graphical session first." ;;
  esac
done
}

umbriel_tty_session() {
umbriel_require_tty
launcher=$(command -v start-umbriel) || die 'The production start-umbriel launcher is missing.'

# A runtime drop-in retains production readiness, portals, locale and shutdown.
# It disappears on normal exit and at reboot; no installed unit is changed.
exec 9>"$XDG_RUNTIME_DIR/umbriel-glass-launch.lock"
flock -n 9 || die 'Another prototype launcher is running.'
dropin="$XDG_RUNTIME_DIR/systemd/user/umbriel.service.d/zzzz-glass-prototype.conf"
[[ ! -e "$dropin" ]] || die "A previous prototype override remains: $dropin. Remove it and run systemctl --user daemon-reload after confirming no prototype session is running."
mkdir -p "$(dirname -- "$dropin")"
owns_dropin=false
# Called by the EXIT trap after the launcher returns.
# shellcheck disable=SC2329
cleanup() {
  status=$?
  trap - EXIT
  if [[ "$owns_dropin" = true ]]; then
    rm -f -- "$dropin"
    systemctl --user daemon-reload || true
  fi
  exit "$status"
}
trap cleanup EXIT
# Wait for the production launcher to finish shutting down before cleanup.
trap ':' HUP INT TERM
python3 - "$dropin" "$@" <<'PY'
import sys
dropin, *command = sys.argv[1:]
def quote(arg):
    return '"' + arg.replace("\\", "\\\\").replace('"', '\\"').replace("%", "%%").replace("$", "$$") + '"'
with open(dropin, "x") as out:
    out.write('[Service]\nExecStart=\nExecStart=' + ' '.join(map(quote, command)) + '\n')
PY
owns_dropin=true
systemctl --user daemon-reload
printf 'Starting prototype session. Session logs: journalctl --user -u umbriel.service -b\n'
# Do not let a configured dinit socket select a different launch path.
unset DINIT_SOCKET_PATH
# Caught signals reset in the child; retain the wrapper until shutdown ends.
"$launcher"

}
