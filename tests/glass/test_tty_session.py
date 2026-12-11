"""Exercise runtime service override ownership without touching the real session."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class TtySessionTests(unittest.TestCase):
    def run_launcher(self, exit_code=0, display='', active='inactive'):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            commands = root/'bin'
            commands.mkdir()
            scripts = {
                'tty': '#!/bin/sh\necho /dev/tty3\n',
                'systemctl': '#!/bin/sh\necho "$*" >> "$XDG_RUNTIME_DIR/calls"\nif [ "$2" = show ]; then echo "$MOCK_STATE"; fi\n',
                'start-umbriel': '#!/bin/sh\ncp "$XDG_RUNTIME_DIR/systemd/user/umbriel.service.d/zzzz-glass-prototype.conf" "$XDG_RUNTIME_DIR/observed"\nexit "$MOCK_EXIT"\n',
            }
            for name, script in scripts.items():
                file = commands/name
                file.write_text(script)
                file.chmod(0o755)
            env = dict(os.environ, PATH=str(commands)+':'+os.environ['PATH'], XDG_RUNTIME_DIR=directory,
                       WAYLAND_DISPLAY=display, WAYLAND_SOCKET='', DISPLAY='', MOCK_EXIT=str(exit_code), MOCK_STATE=active)
            result = subprocess.run(['bash', '-c', 'set -euo pipefail; die() { echo "$*" >&2; exit 1; }; source "$1"; umbriel_tty_session "$2" "$3"',
                                     'test', str(ROOT/'tools/lib/tty-session.sh'), '/tmp/path with spaces/launcher', 'a"b%$c'],
                                    env=env, capture_output=True, text=True)
            observed = (root/'observed').read_text() if (root/'observed').exists() else None
            calls = (root/'calls').read_text() if (root/'calls').exists() else ''
            self.assertFalse((root/'systemd/user/umbriel.service.d/zzzz-glass-prototype.conf').exists())
            return result, observed, calls

    def test_serializes_arguments_and_removes_override(self):
        result, observed, calls = self.run_launcher()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('ExecStart="/tmp/path with spaces/launcher" "a\\"b%%$$c"', observed)
        self.assertEqual(calls.count('daemon-reload'), 2)

    def test_failure_restores_service_and_preserves_status(self):
        result, observed, calls = self.run_launcher(exit_code=23)
        self.assertEqual(result.returncode, 23)
        self.assertIsNotNone(observed)
        self.assertEqual(calls.count('daemon-reload'), 2)

    def test_refuses_existing_desktop_or_service(self):
        for args in ({'display': 'wayland-1'}, {'active': 'active'}):
            result, observed, calls = self.run_launcher(**args)
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(observed)
            self.assertNotIn('daemon-reload', calls)


if __name__ == '__main__':
    unittest.main()
