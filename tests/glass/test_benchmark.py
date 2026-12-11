import contextlib
import csv
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import socket
from types import SimpleNamespace
from unittest.mock import patch, Mock
import tomllib
import unittest

spec = importlib.util.spec_from_file_location('benchmark', Path(__file__).with_name('benchmark.py'))
bench = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bench)


class BenchmarkTests(unittest.TestCase):
    def test_private_runtime_removes_host_session_but_keeps_drm_access(self):
        inherited = dict(DBUS_SESSION_BUS_ADDRESS='unix:path=/host/bus', DBUS_STARTER_ADDRESS='host',
                         DBUS_STARTER_BUS_TYPE='session', NOTIFY_SOCKET='host', SYSTEMD_EXEC_PID='123',
                         MANAGERPID='124', DINIT_SOCKET_PATH='host', UMBRIEL_DINIT_READY_FD='3',
                         WAYLAND_DISPLAY='host', WAYLAND_SOCKET='4', DISPLAY=':0', UMBRIEL_SOCKET='host',
                         WLR_BACKENDS='wayland', WLR_HEADLESS_OUTPUTS='2', LISTEN_FDS='1',
                         XDG_RUNTIME_DIR='/host/runtime', XDG_SESSION_ID='tty-login', XDG_SEAT='seat0',
                         DBUS_SYSTEM_BUS_ADDRESS='unix:path=/system/bus', PATH='/bin')
        with patch.dict(bench.os.environ, inherited, clear=True):
            actual = bench.isolated_environment('/private/runtime')
        self.assertEqual(actual, dict(XDG_RUNTIME_DIR='/private/runtime', WLR_BACKENDS='drm,libinput',
                                     XDG_SESSION_ID='tty-login', XDG_SEAT='seat0', PATH='/bin',
                                     DBUS_SYSTEM_BUS_ADDRESS='unix:path=/system/bus'))

    def test_guard_rejects_foreign_windows_and_layers_by_pid(self):
        with tempfile.TemporaryDirectory() as directory:
            guard = bench.SceneGuard.__new__(bench.SceneGuard)
            guard.root = Path(directory)
            guard.children = [SimpleNamespace(pid=123)]
            guard.inspect('windows', [{'pid': 123, 'app_id': 'glass-benchmark'}])
            for kind, entry in (('windows', {'pid': 456, 'app_id': 'peepers'}),
                                ('windows', {'pid': 456, 'app_id': 'glass-benchmark'}),
                                ('layers', {'pid': 456, 'namespace': 'panel'})):
                with self.assertRaisesRegex(RuntimeError, 'Unexpected'):
                    guard.inspect(kind, [entry])
                saved = json.loads((guard.root/'contamination.json').read_text())
                self.assertEqual(saved['clients'], [entry])

    def test_event_guard_handles_partial_messages_and_disconnection(self):
        with tempfile.TemporaryDirectory() as directory:
            incoming, outgoing = socket.socketpair()
            try:
                guard = bench.SceneGuard.__new__(bench.SceneGuard)
                guard.root = Path(directory)
                guard.children = [SimpleNamespace(pid=123)]
                guard.pending = b''
                guard.connection = incoming
                incoming.setblocking(False)
                outgoing.sendall(b'{"event":"windows","data":[')
                guard.check()
                outgoing.sendall(b'{"pid":456,"app_id":"peepers"}]}\n')
                with self.assertRaisesRegex(RuntimeError, 'Unexpected windows'):
                    guard.check()
                outgoing.close()
                with self.assertRaisesRegex(RuntimeError, 'disconnected'):
                    guard.check()
            finally:
                incoming.close()
                outgoing.close()

    def test_isolated_runner_uses_direct_process_and_cleans_up_on_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/'failure.txt').write_text('injected failure')
            process = Mock(pid=123, returncode=0)
            process.poll.return_value = None
            with patch.dict(bench.os.environ, {'XDG_RUNTIME_DIR': directory}), \
                 patch.object(bench.subprocess, 'Popen', return_value=process) as spawn, \
                 patch.object(bench.os, 'killpg') as kill:
                with self.assertRaisesRegex(RuntimeError, 'failed'):
                    bench.isolated_session(root)
                argv = spawn.call_args.args[0]
                self.assertEqual(argv[-2:], ['compositor', str(root)])
                self.assertNotIn('start-umbriel', argv)
                env = spawn.call_args.kwargs['env']
                self.assertNotEqual(env['XDG_RUNTIME_DIR'], directory)
                self.assertNotIn('DBUS_SESSION_BUS_ADDRESS', env)
                kill.assert_called_with(123, bench.signal.SIGTERM)
                process.wait.assert_called_once_with(timeout=5)
                self.assertFalse(Path(env['XDG_RUNTIME_DIR']).exists())

    def test_realistic_workload_has_one_foreground_window_and_scrolling(self):
        self.assertEqual(bench.REALISTIC_WORKLOADS, ('idle', 'move', 'resize', 'scroll'))
        rules = tomllib.loads(bench.config('glass'))['window_rule']
        document = next(rule for rule in rules if rule['match']['app_id'] == '^glass-benchmark-document$')
        self.assertEqual(document['backdrop_effect'], 'off')
        self.assertFalse(document['blur'])
        self.assertEqual(document['title_bar'], 'off')

    def test_papers_selection_and_explicit_override(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/'papers').mkdir()
            bench.save(root/'papers/state.json', {'outputs': {'eDP-1': {
                'path': '/tmp/current-wallpaper.jpg', 'media': 'image', 'mode': 'cover'}}})
            with patch.dict(bench.os.environ, {'XDG_STATE_HOME': directory}):
                self.assertEqual(bench.selected_wallpaper(None, None), (Path('/tmp/current-wallpaper.jpg'), 'eDP-1'))
                self.assertEqual(bench.selected_wallpaper('/tmp/override.png', 'DP-1'), (Path('/tmp/override.png'), 'DP-1'))
                bench.save(root/'papers/state.json', {'outputs': {'eDP-1': {}, 'DP-1': {}}})
                with self.assertRaisesRegex(ValueError, 'multiple outputs'):
                    bench.selected_wallpaper(None, None)

    def test_modes_preserve_input_geometry_and_alpha(self):
        configs = {m: tomllib.loads(bench.config(m, 1.25, 'DP-1', ['DP-2'])) for m in bench.MODES}
        first = configs['off']
        for mode, config in configs.items():
            self.assertEqual(config['colors'], first['colors'])
            self.assertEqual(config['appearance']['title_bar'], first['appearance']['title_bar'])
            self.assertEqual(config['effects']['preset']['glass']['backdrop_input'],
                             first['effects']['preset']['glass']['backdrop_input'])
            shader = config['effects']['preset']['glass']['shader']
            self.assertTrue(shader.endswith('frosting-only.glsl' if mode == 'frosting' else 'glass/shader.glsl'))
            self.assertEqual(config['output']['DP-1']['scale'], 1.25)
            self.assertFalse(config['output']['DP-2']['enabled'])
            self.assertEqual(config['appearance']['blur']['enabled'], mode.startswith('native'))
            self.assertEqual(config['appearance']['blur']['include_title_bar'], mode == 'native_combined')
            self.assertEqual(config['window_rule'][0]['blur'], mode.startswith('native'))
            self.assertEqual(config['window_rule'][0]['backdrop_effect'], 'glass' if mode in ('glass', 'frosting') else 'off')

    def test_stage_report_keeps_zero_work_distinct_from_missing_and_counts_calls(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/'metrics').mkdir()
            header = ('start_ns,commit_seq,cpu_build_ns,cpu_submit_ns,render_complete_ns,commit_ok,'
                      'scratch_bytes,cache_bytes,allocations,stage_valid,'
                      'backdrop_ns,blur_ns,material_ns,composite_ns,'
                      'backdrop_calls,blur_calls,material_calls,composite_calls\n')
            (root/'metrics/frames-test.csv').write_text(header +
                '1,1,1,1,900000,1,1024,0,1,1,800000,400000,200000,100000,1,1,1,1\n'
                '2,2,1,1,900000,1,1024,0,1,1,0,0,0,0,0,0,0,0\n'
                '3,3,1,1,900000,1,1024,0,1,0,-1,-1,-1,-1,-1,-1,-1,-1\n')
            phase = dict(mode='frosting', scale=1, count=1, repeat=0, workload='move',
                         start_ns=0, end_ns=10**9, late_ticks=0, stage_timings=True,
                         cpu_before={'cpu_seconds': 0}, cpu_after={'cpu_seconds': .1, 'rss_bytes': 1024})
            (root/'phases.jsonl').write_text(json.dumps(phase)+'\n')
            bench.save(root/'status.json', {'complete': True})
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertTrue(bench.report(root))
            row = json.loads((root/'summary.json').read_text())[0]
            self.assertEqual(row['stage_timed_frames'], 2)
            self.assertEqual(row['missing_stage_timers'], 1)
            self.assertEqual(row['blur_median_ms'], 0)
            self.assertEqual(row['blur_p95_ms'], .4)
            self.assertEqual(row['backdrop_calls_per_frame'], .5)
            self.assertIn('WARNING: missing stage samples', output.getvalue())

    def test_missing_timers_are_not_zero(self):
        self.assertIsNone(bench.percentile([], .95))
        self.assertEqual(bench.percentile([4, 1, 2, 3], .5), 2)
        self.assertEqual(bench.percentile([4, 1, 2, 3], .95), 4)

    def test_report_idle_active_failure_and_phase_boundaries(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/'metrics').mkdir()
            (root/'metrics/frames-test.csv').write_text(
                'start_ns,commit_seq,cpu_build_ns,cpu_submit_ns,render_complete_ns,commit_ok,scratch_bytes,cache_bytes,allocations\n'
                '1000000000,1,1000000,200000,-1,1,1024,2048,3\n'
                '2000000000,2,3000000,400000,5000000,0,4096,2048,4\n')
            phases = []
            for start, workload in ((0, 'idle'), (1, 'move'), (2, 'resize'), (3, 'move')):
                phases.append(dict(mode='glass', scale=1, count=1, repeat=0, workload=workload,
                                   start_ns=start*10**9, end_ns=(start+1)*10**9, late_ticks=0,
                                   cpu_before={'cpu_seconds': 1}, cpu_after={'cpu_seconds': 1.25, 'rss_bytes': 8192}))
            (root/'phases.jsonl').write_text(''.join(json.dumps(p)+'\n' for p in phases))
            bench.save(root/'status.json', {'complete': True})
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertFalse(bench.report(root))
            rows = json.loads((root/'summary.json').read_text())
            self.assertTrue(rows[0]['valid'])  # Idle requires no frames.
            self.assertEqual(rows[1]['frames'], 1)  # End is exclusive.
            self.assertEqual(rows[1]['missing_timers'], 1)
            self.assertIsNone(rows[1]['render_complete_p95_ms'])
            self.assertEqual(rows[1]['cpu_percent'], 25)
            self.assertFalse(rows[2]['valid'])  # Failed commit.
            self.assertFalse(rows[3]['valid'])  # Active but no frames.
            phases[1]['workload'] = 'scroll'
            (root/'phases.jsonl').write_text(''.join(json.dumps(p)+'\n' for p in phases))
            with contextlib.redirect_stdout(io.StringIO()):
                bench.report(root)
            self.assertFalse(json.loads((root/'summary.json').read_text())[1]['valid'])
            phases[1]['scroll_acknowledgements'] = 1
            (root/'phases.jsonl').write_text(''.join(json.dumps(p)+'\n' for p in phases))
            with contextlib.redirect_stdout(io.StringIO()):
                bench.report(root)
            self.assertTrue(json.loads((root/'summary.json').read_text())[1]['valid'])
            bench.save(root/'contamination.json', {'reason': 'Peepers visible throughout run'})
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertFalse(bench.report(root))
            self.assertIn('INVALID (unexpected clients)', output.getvalue())
            rows = json.loads((root/'summary.json').read_text())
            self.assertTrue(all(row['contaminated'] and not row['valid'] for row in rows))


if __name__ == '__main__':
    unittest.main()
