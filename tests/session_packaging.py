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
            assert present == (mode in ("both", manager)), (mode, name, present)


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
[ "$*" = '--user --quiet list' ] && [ "$DINIT_AVAILABLE" = 1 ]
""",
            "dbus-update-activation-environment": "#!/bin/sh\nexit 0\n",
        }.items():
            path = root / name
            path.write_text(script)
            path.chmod(0o700)

        # Explicit arguments keep the dinit and direct paths out of session supervision.
        cases = (
            ("both", True, True, False, "systemd"),
            ("both", True, True, True, "dinit"),
            ("both", False, True, False, "dinit"),
            ("both", False, False, False, "direct"),
            ("systemd", True, True, True, "systemd"),
            ("systemd", False, True, True, "direct"),
            ("dinit", True, True, False, "dinit"),
            ("dinit", True, False, False, "direct"),
            ("none", True, True, False, "direct"),
            ("none", True, True, True, "direct"),
        )
        for mode, systemd, dinit, explicit, expected in cases:
            trace.write_text("")
            env = {
                "HOME": temp,
                "PATH": temp + os.pathsep + os.environ["PATH"],
                "UMBRIEL_LOGIN_REENTRY": "1",
                "DBUS_SESSION_BUS_ADDRESS": f"unix:path={root / 'bus'}",
                "TRACE": str(trace),
                "SYSTEMD_AVAILABLE": str(int(systemd)),
                "DINIT_AVAILABLE": str(int(dinit)),
            }
            if explicit:
                env["DINIT_SOCKET_PATH"] = str(root / "dinit.sock")
            result = subprocess.run(
                ["sh", str(launchers[mode]), "-c", "printf direct"],
                env=env,
                text=True,
                capture_output=True,
                timeout=10,
            )
            calls = trace.read_text()
            assert result.returncode == 0, (mode, result, calls)
            systemd_started = "systemd --user --wait start umbriel.service\n" in calls
            assert systemd_started == (expected == "systemd"), (mode, expected, calls)
            assert result.stdout == ("" if systemd_started else "direct"), result
            if mode == "dinit":
                assert "systemd " not in calls, calls
            if mode == "systemd":
                assert "dinit " not in calls, calls
            if mode == "none":
                assert not calls, calls
            if expected == "dinit":
                assert "dinit --user --quiet list\n" in calls, calls
                assert dinit


if __name__ == "__main__":
    build_dir, mode, both, systemd, dinit, none = sys.argv[1:]
    check_installed(Path(build_dir), mode)
    check_launchers({"both": both, "systemd": systemd, "dinit": dinit, "none": none})
