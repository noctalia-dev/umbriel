"""Check installed service files and native launcher selection for each init mode."""

import json
import os
from pathlib import Path
import shutil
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
        runner = root / "desktop runner"
        for mode, source in launchers.items():
            directory = root / mode
            directory.mkdir()
            launcher = directory / "start-umbriel"
            shutil.copyfile(source, launcher)
            launcher.chmod(0o700)
            (directory / "start-umbriel-desktop").symlink_to(launcher.name)
        for name, script in {
            "systemctl": """#!/bin/sh
printf 'systemd %s\n' "$*" >> "$TRACE"
case "$*" in
  '--user show-environment') [ "$SYSTEMD_AVAILABLE" = 1 ]; exit $? ;;
  '--user list-units '*) case ",${5#--state=}," in *",$ACTIVE,"*) echo "umbriel.service loaded $ACTIVE" ;; esac ;;
esac
exit 0
""",
            "dinitctl": """#!/bin/sh
printf 'dinit %s\n' "$*" >> "$TRACE"
case "$*" in
  '--user --quiet list') [ "$DINIT_AVAILABLE" = 1 ]; exit $? ;;
  '--user --quiet is-started umbriel') exit 1 ;;
  '--user --quiet start dbus') [ "$NAMED" = 1 ] || exit 42 ;;
  '--user --quiet start sample-desktop') exit 43 ;;
esac
exit 0
""",
            runner.name: """#!/bin/sh
set -eu
[ "$#" -eq 2 ] && [ "$2" = /bin/sh ] || exit 1
[ "$UMBRIEL_DEFAULT_CONFIG" = '/test data/umbriel/config.toml' ] || exit 1
printf 'runner %s %s\\n' "$UMBRIEL_DESKTOP_ID" "$1" >> "$TRACE"
if [ "$1" = direct ]; then printf direct; exit 0; fi
[ "$1" = dinit ] && [ "$UMBRIEL_DINIT_READY_FD" = 3 ] || exit 1
if [ "${FAIL_READY:-}" = 1 ]; then exit 1; fi
printf 'READY=1\\n' >&3
exec sleep 10
""",
            "dbus-update-activation-environment": "#!/bin/sh\nexit 0\n",
        }.items():
            path = root / name
            path.write_text(script)
            path.chmod(0o700)

        env = {
            "HOME": temp,
            "PATH": temp + os.pathsep + os.environ["PATH"],
            "XDG_RUNTIME_DIR": temp,
            "UMBRIEL_LOGIN_REENTRY": "1",
            "DBUS_SESSION_BUS_ADDRESS": f"unix:path={root / 'bus'}",
            "TRACE": str(trace),
            "SYSTEMD_AVAILABLE": "1",
            "UMBRIEL_DESKTOP_ID": "stale",
            "UMBRIEL_DEFAULT_CONFIG": "stale",
            "UMBRIEL_DESKTOP_CONFIG": "stale",
        }
        named = root / "all/start-umbriel-desktop"
        invalid = ["", "umbriel", "Sample", "sämple", "a-b", "a/b", "_a", "2", "a\n", "x" * 64]
        for args in [[], ["sample"], ["sample", runner, "extra"], ["sample", runner.name],
                     ["sample", root], ["sample", trace], *([name, runner] for name in invalid)]:
            trace.write_text("")
            result = subprocess.run([named, *args], env=env, cwd=root, text=True, capture_output=True, timeout=10)
            assert result.returncode == 2 and "usage:" in result.stderr, (args, result)
            assert not trace.read_text(), args
        for command in ([root / "all/start-umbriel"], [named, "sample", runner]):
            for state in ("active", "activating"):
                trace.write_text("")
                result = subprocess.run(command, env=dict(env, ACTIVE=state), capture_output=True, timeout=10)
                assert result.returncode == 1 and b"already running" in result.stderr, (command, state, result)
                assert trace.read_text().splitlines() == [
                    "systemd --user show-environment",
                    "systemd --user list-units --plain --no-legend --state=active,activating "
                    "umbriel.service umbriel@*.service",
                ]
        trace.write_text("")
        failed = subprocess.run([named, "sample", runner],
                                env=dict(env, SYSTEMD_AVAILABLE="0", DINIT_AVAILABLE="1", NAMED="1", FAIL_READY="1"),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10)
        calls = trace.read_text()
        assert failed.returncode == 1 and "runner sample dinit" in calls, calls
        assert " start sample-desktop" not in calls and " trigger umbriel" not in calls, calls
        assert calls.count(" stop --force --ignore-unstarted sample-desktop\n") == 1, calls
        boundary = "a" + "_9" * 31
        trace.write_text("")
        subprocess.run([root / "none/start-umbriel-desktop", boundary, runner], env=env,
                       capture_output=True, timeout=10, check=True)
        assert trace.read_text().strip() == f"runner {boundary} direct"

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
            case_env = dict(env, SYSTEMD_AVAILABLE=str(int(systemd)), DINIT_AVAILABLE=str(int(dinit)))
            if explicit_socket:
                case_env["DINIT_SOCKET_PATH"] = str(root / "dinit.sock")
            for args in ([], ["-c", "printf direct"], ["sample", runner]):
                desktop = bool(args and args[0] == "sample")
                launcher = root / mode / ("start-umbriel-desktop" if desktop else "start-umbriel")
                trace.write_text("")
                with (root / "output").open("w+") as output:
                    result = subprocess.run(
                        [launcher, *args], env=dict(case_env, NAMED=str(int(desktop))),
                        input="printf direct\n", text=True, stdout=output, timeout=10,
                    )
                    output.seek(0)
                    text = output.read()
                calls = trace.read_text()
                route = "direct" if expected == "dinit" and args and not desktop else expected
                context = (mode, systemd, dinit, explicit_socket, args, route, calls, text)
                unit = "umbriel@sample.service" if desktop else "umbriel.service"
                systemd_started = f"systemd --user --wait start {unit}\n" in calls
                dinit_started = "dinit --user --quiet start dbus\n" in calls
                assert systemd_started == (route == "systemd"), context
                assert dinit_started == (route == "dinit"), context
                # Plain startup fails at dbus, named startup at the desktop after readiness.
                expected_status = (43 if desktop else 42) if route == "dinit" else 0
                assert result.returncode == expected_status, (context, result)
                assert text == ("direct" if route == "direct" else ""), context
                for line in calls.splitlines():
                    if " import-environment " in line or " setenv " in line:
                        assert not {"UMBRIEL_DESKTOP_ID", "UMBRIEL_DEFAULT_CONFIG", "UMBRIEL_DESKTOP_CONFIG",
                                    "desktop_id", "desktop_runner"}.intersection(line.split()), context
                if desktop and route == "dinit":
                    ordered = [
                        "runner sample dinit", "dinit --user --quiet trigger umbriel",
                        "dinit --user --quiet start umbriel", "dinit --user --quiet start umbriel-session",
                        "dinit --user --quiet start sample-desktop",
                        "dinit --user --quiet stop --force --ignore-unstarted sample-desktop",
                        "dinit --user --quiet stop --force --ignore-unstarted umbriel",
                    ]
                    assert [line for line in calls.splitlines() if line in ordered] == ordered, context
                    assert " enable " not in calls and not (root / ".config").exists(), context
                if mode == "dinit":
                    assert "systemd " not in calls, context
                if mode == "systemd":
                    assert "dinit " not in calls, context
                if mode == "none":
                    assert calls == ("runner sample direct\n" if desktop else ""), context
                if expected == "dinit":
                    assert "dinit --user --quiet list\n" in calls, context


if __name__ == "__main__":
    build_dir, mode, all_managers, systemd, dinit, none = sys.argv[1:]
    check_installed(Path(build_dir), mode)
    check_launchers({"all": all_managers, "systemd": systemd, "dinit": dinit, "none": none})
