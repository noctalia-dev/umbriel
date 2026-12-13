"""Check installed service files and native launcher selection for each init mode."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check_installed(build_dir, mode):
    installed = json.loads((build_dir / "meson-info/intro-installed.json").read_text())
    paths = set(installed.values())
    services = {
        "systemd": (
            "lib/systemd/user/umbriel.service",
            "lib/systemd/user/umbriel-session.target",
            "lib/systemd/user/umbriel-shutdown.target",
        ),
        "dinit": (
            "lib/dinit.d/user/umbriel",
            "lib/dinit.d/user/umbriel-session",
        ),
    }
    for manager, files in services.items():
        for name in files:
            present = any(path.endswith("/" + name) for path in paths)
            assert present == (mode in ("all", manager)), (mode, name, present)


def check_launchers(launchers):
    with tempfile.TemporaryDirectory(prefix="umbriel-session-packaging-") as temp:
        root = Path(temp)
        trace = root / "trace"
        for name, script in {
            "systemctl": """#!/bin/sh
printf 'systemd %s\n' "$*" >> "$TRACE"
case "$*" in
  '--user show-environment') [ "$SYSTEMD_AVAILABLE" = 1 ]; exit $? ;;
  '--user --quiet is-active umbriel.service') exit 1 ;;
esac
exit 0
""",
            "dinitctl": """#!/bin/sh
printf 'dinit %s\n' "$*" >> "$TRACE"
case "$*" in
  '--user --quiet list') [ "$DINIT_AVAILABLE" = 1 ]; exit $? ;;
  '--user --quiet is-started umbriel') exit 1 ;;
  '--user --quiet start dbus') exit 42 ;;
esac
exit 0
""",
            "dbus-update-activation-environment": "#!/bin/sh\nexit 0\n",
        }.items():
            path = root / name
            path.write_text(script)
            path.chmod(0o700)

        cases = (
            ("all", True, True, False, "systemd"),
            ("all", True, True, True, "dinit"),
            ("all", False, True, False, "dinit"),
            ("all", False, False, False, "direct"),
            ("systemd", True, True, True, "systemd"),
            ("systemd", False, True, True, "direct"),
            ("dinit", True, True, False, "dinit"),
            ("dinit", True, False, False, "direct"),
            ("none", True, True, False, "direct"),
            ("none", True, True, True, "direct"),
        )
        for mode, systemd, dinit, explicit_socket, expected in cases:
            env = {
                "HOME": temp,
                "PATH": temp + os.pathsep + os.environ["PATH"],
                "UMBRIEL_LOGIN_REENTRY": "1",
                "DBUS_SESSION_BUS_ADDRESS": f"unix:path={root / 'bus'}",
                "TRACE": str(trace),
                "SYSTEMD_AVAILABLE": str(int(systemd)),
                "DINIT_AVAILABLE": str(int(dinit)),
            }
            if explicit_socket:
                env["DINIT_SOCKET_PATH"] = str(root / "dinit.sock")
            # Native dinit startup stops at the stubbed bus start failure.
            # With explicit arguments it must launch directly instead.
            for args in ([], ["-c", "printf direct"]):
                trace.write_text("")
                result = subprocess.run(
                    ["sh", str(launchers[mode]), *args],
                    env=env,
                    input="printf direct\n",
                    text=True,
                    capture_output=True,
                    timeout=10,
                )
                calls = trace.read_text()
                route = "direct" if expected == "dinit" and args else expected
                context = (mode, systemd, dinit, explicit_socket, args, route, calls)
                systemd_started = "systemd --user --wait start umbriel.service\n" in calls
                dinit_started = "dinit --user --quiet start dbus\n" in calls
                assert systemd_started == (route == "systemd"), context
                assert dinit_started == (route == "dinit"), context
                assert result.returncode == (42 if route == "dinit" else 0), (context, result)
                assert result.stdout == ("direct" if route == "direct" else ""), (context, result)
                if mode == "dinit":
                    assert "systemd " not in calls, context
                if mode == "systemd":
                    assert "dinit " not in calls, context
                if mode == "none":
                    assert not calls, context
                if expected == "dinit":
                    assert "dinit --user --quiet list\n" in calls, context


if __name__ == "__main__":
    build_dir, mode, all_managers, systemd, dinit, none = sys.argv[1:]
    check_installed(Path(build_dir), mode)
    check_launchers({"all": all_managers, "systemd": systemd, "dinit": dinit, "none": none})
