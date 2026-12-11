#!/usr/bin/env python3
"""Isolated compositor workloads and a report using existing IPC/Wayland clients."""
import argparse
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import shlex
import signal
import select
import socket
import subprocess
import sys
import tempfile
import time
import traceback

REPO = Path(__file__).resolve().parents[2]
MODES = ('off', 'native_live', 'native_combined', 'native_cached', 'frosting', 'glass')
STAGES = ('backdrop', 'blur', 'material', 'composite')
WORKLOADS = ('idle', 'move', 'resize', 'backdrop', 'churn')
REALISTIC_WORKLOADS = ('idle', 'move', 'resize', 'scroll')


def sha256(file):
    with file.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save(file, value):
    file.write_text(json.dumps(value, indent=2) + '\n')


def config(mode, scale=1, output=None, others=(), shader=None):
    if shader is None:
        shader = REPO / ('tests/fixtures/glass/frosting-only.glsl' if mode == 'frosting'
                         else 'examples/effects/backdrop/glass/shader.glsl')
    text = f'''[general]
xwayland = false
show_cheatsheet = false
autostart = []
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 10
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = {str(mode.startswith('native')).lower()}
optimized = {str(mode == 'native_cached').lower()}
include_title_bar = {str(mode == 'native_combined').lower()}
radius = 5
passes = 3
noise = 0.0
brightness = 1.0
contrast = 1.0
saturation = 1.0
[appearance.title_bar]
mode = "forced"
height = 40
[colors]
backdrop = "#563C86FF"
[colors.title_bar]
background = "#0000000D"
background_unfocused = "#0000000D"
[effects]
in_capture = true
[effects.preset.glass]
kind = "backdrop"
shader = {json.dumps(str(shader))}
[effects.preset.glass.backdrop_input]
blur_radius = 5
blur_passes = 3
padding = 32
include_title_bar = true
[[window_rule]]
match.app_id = "^glass-benchmark$"
default_floating = true
blur = {str(mode.startswith('native')).lower()}
backdrop_effect = "{'glass' if mode in ('glass', 'frosting') else 'off'}"
blur_ignore_alpha = 0.01
default_position = {{ x = 60, y = 100, anchor = "top_left" }}
[[window_rule]]
match.app_id = "^glass-benchmark-document$"
default_floating = true
title_bar = "off"
blur = false
backdrop_effect = "off"
default_position = {{ x = 40, y = 80, anchor = "top_left" }}
'''
    if output:
        text += f'\n[output.{json.dumps(output)}]\nscale = {scale}\n'
    for name in others:
        text += f'\n[output.{json.dumps(name)}]\nenabled = false\n'
    return text


def ipc(cmd, **fields):
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(15)
        connection.connect(os.environ['UMBRIEL_SOCKET'])
        connection.sendall((json.dumps(dict(cmd=cmd, **fields)) + '\n').encode())
        with connection.makefile('r') as stream:
            result = json.loads(stream.readline())
    if 'err' in result:
        raise RuntimeError(f'{cmd}: {result["err"]}')
    return result['ok']


def action(name, **fields):
    return ipc('action', action=name, **fields)


def windows():
    return sorted((w for w in ipc('windows') if w['app_id'] == 'glass-benchmark'), key=lambda w: w['title'])


class SceneGuard:
    """Observe existing IPC events without polling or scheduling compositor frames."""
    def __init__(self, root, children):
        self.root = root
        self.children = children
        self.pending = b''
        self.connection = socket.socket(socket.AF_UNIX)
        self.connection.settimeout(15)
        self.connection.connect(os.environ['UMBRIEL_SOCKET'])
        self.connection.sendall(b'{"cmd":"subscribe","events":["windows","layers"]}\n')
        self.connection.setblocking(False)

    def inspect(self, kind, entries):
        owned = {p.pid for p in self.children}
        unexpected = [entry for entry in entries if entry.get('pid') not in owned]
        if unexpected:
            evidence = dict(reason='Unexpected clients in benchmark scene', kind=kind,
                            observed_ns=time.monotonic_ns(), clients=unexpected)
            save(self.root / 'contamination.json', evidence)
            raise RuntimeError(f'Unexpected {kind}: {unexpected}; benchmark invalidated')

    def check(self):
        while select.select([self.connection], [], [], 0)[0]:
            chunk = self.connection.recv(65536)
            if not chunk:
                raise RuntimeError('Benchmark scene monitor disconnected')
            self.pending += chunk
            while b'\n' in self.pending:
                line, self.pending = self.pending.split(b'\n', 1)
                event = json.loads(line)
                if 'err' in event:
                    raise RuntimeError(f'Scene subscription failed: {event}')
                if event.get('event') in ('windows', 'layers'):
                    self.inspect(event['event'], event['data'])

    def snapshot(self):
        self.check()
        for kind in ('windows', 'layers'):
            self.inspect(kind, ipc(kind))

    def close(self):
        self.connection.close()


def wait_for(predicate, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(.02)
    raise RuntimeError('Timed out waiting for benchmark clients')


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    if process.stdout:
        process.stdout.close()
    if process.stdin:
        try:
            process.stdin.close()
        except BrokenPipeError:
            pass


def proc_stats(pid):
    # stat's comm may contain spaces or parentheses.
    fields = Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()
    status = Path(f'/proc/{pid}/status').read_text().splitlines()
    rss = next(int(line.split()[1]) * 1024 for line in status if line.startswith('VmRSS:'))
    return dict(cpu_seconds=(int(fields[11]) + int(fields[12])) / os.sysconf('SC_CLK_TCK'), rss_bytes=rss)


def read_reply(process, prefix, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not select.select([process.stdout], [], [], max(0, deadline-time.monotonic()))[0]:
            break
        line = process.stdout.readline()
        if not line:
            raise RuntimeError('Benchmark client exited before acknowledgement')
        if line.startswith(prefix):
            return line.decode().strip()
    raise RuntimeError('Benchmark client acknowledgement timed out')


def selected_wallpaper(explicit, output):
    if explicit:
        return Path(explicit).expanduser().resolve(), output
    state_file = Path(os.environ.get('XDG_STATE_HOME', Path.home()/'.local/state'))/'papers/state.json'
    state = json.loads(state_file.read_text())['outputs']
    if output is None:
        if len(state) != 1:
            raise ValueError('Select --output or --wallpaper when Papers has multiple outputs')
        output = next(iter(state))
    choice = state[output]
    if choice.get('media') != 'image' or choice.get('mode') != 'cover':
        raise ValueError('Use --wallpaper for a static cover image; the selected Papers item is not one')
    return Path(choice['path']).expanduser().resolve(), output


def session(root):
    opts = json.loads((root / 'options.json').read_text())
    build = Path(opts.get('build_dir', REPO/'build-debug'))
    realistic = opts.get('profile', 'synthetic') == 'realistic'
    # Only the compositor entry point supplies this marker. Never target a host session.
    if os.environ.get('UMBRIEL_BENCHMARK_DIR') != str(root / 'metrics'):
        raise RuntimeError('Session driver must be launched by its benchmark compositor')
    pid = int(os.environ['UMBRIEL_BENCHMARK_PID'])
    children = []
    log = (root / 'clients.log').open('w')
    phases = (root / 'phases.jsonl').open('w', buffering=1)
    successful = False
    guard = None
    try:
        guard = SceneGuard(root, children)
        guard.snapshot()
        outputs = ipc('outputs')
        enabled = [o for o in outputs if o['enabled']]
        output = next((o for o in enabled if o['name'] == opts['output']), None) if opts['output'] else next((o for o in enabled if o['focused']), enabled[0])
        if output is None:
            raise RuntimeError('Requested output is not enabled')
        name = output['name']
        others = [o['name'] for o in outputs if o['name'] != name]
        save(root / 'outputs-before.json', outputs)
        background_args = [build/'tests/layer-client', name, '0']
        background_env = dict(os.environ, LAYER_CONTROL='1')
        if realistic:
            background_env['WALLPAPER_PNG'] = str(root/'wallpaper.png')
        else:
            background_args.append('bottom-layer')
        bg = subprocess.Popen(background_args, env=background_env, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=log, bufsize=0)
        children.append(bg)
        read_reply(bg, b'ready')

        def background(command):
            bg.stdin.write((command + '\n').encode())
            bg.stdin.flush()
            return read_reply(bg, b'done ' + command.split()[1].encode() + b' ')

        def launch(index):
            p = subprocess.Popen([build/'tests/unmap-client', f'bench-{index}', str(opts['width']), str(opts['height'])],
                                 env=dict(os.environ, APP_ID='glass-benchmark', FILL_COLOR='0x0D000000', FOLLOW_CONFIGURES='1'),
                                 stdin=subprocess.PIPE, stdout=log, stderr=log)
            children.append(p)
            return p

        for scale in opts['scales']:
            for count in opts['counts']:
                for repeat in range(opts['repeats']):
                    modes = opts.get('modes', MODES)
                    order = modes if repeat % 2 == 0 else tuple(reversed(modes))
                    for mode in order:
                        cfg = root / f'{mode}-{scale}.toml'
                        shader = root / ('frosting-only.glsl' if mode == 'frosting' else 'shader.glsl')
                        cfg.write_text(config(mode, scale, name, others, shader))
                        ipc('config-replace', args=[str(cfg)])
                        ipc('settle')
                        current = next(o for o in ipc('outputs') if o['name'] == name)
                        area = current['usable_area']
                        if opts['width'] + 150 + count * 12 > area['width'] or opts['height'] + 190 + count * 12 > area['height']:
                            raise RuntimeError(f'Requested geometry does not fit {name} at scale {scale}; choose a smaller --size')
                        for workload in (REALISTIC_WORKLOADS if realistic else WORKLOADS):
                            document = None
                            if workload == 'scroll':
                                document = subprocess.Popen(
                                    [build/'tests/unmap-client', 'Scrolling document', str(opts['width']+120), str(opts['height']+120)],
                                    env=dict(os.environ, APP_ID='glass-benchmark-document', SCROLL_DOCUMENT='1', OPAQUE_BUFFER='1', FOLLOW_CONFIGURES='1'),
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, bufsize=0)
                                children.append(document)
                                wait_for(lambda: any(w['app_id'] == 'glass-benchmark-document' for w in ipc('windows')))
                                ipc('settle')
                            clients = [launch(i) for i in range(count)]
                            ws = wait_for(lambda: (w if len(w := windows()) == count else None))
                            for i, w in enumerate(ws):
                                action('window-move-to', anchor='top_left', x=60+i*12, y=100+i*12, window=w['id'])
                            ipc('settle')
                            ws = windows()
                            if any((w['w'], w['h']) != (opts['width'], opts['height']) for w in ws):
                                raise RuntimeError(f'Client geometry differs from requested size: {ws}')
                            # Warm all modes with the same movement; retire old scratch buffers.
                            for i in range(max(10, int(opts['warmup'] * opts['hz']))):
                                action('window-move-to', anchor='top_left', x=60+i%2, y=100, window=ws[-1]['id'])
                                time.sleep(1 / opts['hz'])
                            action('window-move-to', anchor='top_left', x=60+(count-1)*12, y=100+(count-1)*12, window=ws[-1]['id'])
                            if not realistic:
                                background('color reset FF5577AA')
                            ipc('settle')
                            time.sleep(.15)  # Quiescence before the measured idle interval.
                            guard.snapshot()
                            initial = windows()
                            before = proc_stats(pid)
                            start = time.monotonic_ns()
                            ticks = 0
                            skipped = 0
                            scroll_acknowledgements = 0
                            last_scroll_reply = None
                            next_tick = start / 1e9
                            while (time.monotonic_ns() - start) / 1e9 < opts['seconds']:
                                guard.check()
                                if workload == 'move':
                                    for i, w in enumerate(ws):
                                        x = 60 + i*12 + round(30 * (1 + math.sin(ticks / opts['hz'] * 4)))
                                        action('window-move-to', anchor='top_left', x=x, y=100+i*12, window=w['id'])
                                elif workload == 'resize':
                                    action('window-modify-width-right', delta=.01 if ticks % 2 == 0 else -.01)
                                    action('window-modify-height-down', delta=.01 if ticks % 2 == 0 else -.01)
                                elif workload == 'backdrop':
                                    background(f'color frame{ticks} {0xff000000 | ((ticks * 977) & 0xffffff):08X}')
                                elif workload == 'scroll':
                                    document.stdin.write(b'S'); document.stdin.flush()
                                    last_scroll_reply = read_reply(document, b'scrolled ')
                                    scroll_acknowledgements += 1
                                elif workload == 'churn' and ticks % max(1, round(opts['hz'] / 4)) == 0:
                                    stop(clients[-1])
                                    wait_for(lambda: len(windows()) == count-1 or None)
                                    clients[-1] = launch(count-1)
                                    wait_for(lambda: len(windows()) == count)
                                ticks += 1
                                next_tick += 1 / opts['hz']
                                delay = next_tick - time.monotonic()
                                if delay > 0:
                                    time.sleep(delay)
                                else:
                                    skipped += 1
                                    next_tick = time.monotonic()
                            end = time.monotonic_ns()
                            after = proc_stats(pid)
                            guard.snapshot()
                            record = dict(mode=mode, scale=scale, count=count, repeat=repeat, workload=workload,
                                          start_ns=start, end_ns=end, ticks=ticks, late_ticks=skipped, output=current,
                                          profile=opts.get('profile', 'synthetic'),
                                          stage_timings=opts.get('stage_timings', False),
                                          scroll_acknowledgements=scroll_acknowledgements, last_scroll_reply=last_scroll_reply,
                                          scene_windows=ipc('windows'),
                                          windows_before=initial, windows_after=windows(), cpu_before=before, cpu_after=after)
                            phases.write(json.dumps(record) + '\n')
                            print(f'{mode} scale={scale} windows={count} {workload} repeat={repeat+1}', flush=True)
                            # Captures are deliberately outside timed intervals.
                            if repeat == 0 and workload in ('idle', 'scroll') and opts['captures']:
                                if document is not None:
                                    # Timed tick counts can differ. Reset the document so
                                    # visual comparisons use identical source pixels.
                                    document.stdin.write(b'0'); document.stdin.flush()
                                    read_reply(document, b'scrolled 0')
                                    ipc('settle')
                                subprocess.run(['grim', '-o', name, str(root / f'{mode}-{scale}-{count}{"-scroll" if workload == "scroll" else ""}.png')], check=True)
                            for p in clients:
                                stop(p)
                            if document is not None:
                                stop(document)
                            wait_for(lambda: not ipc('windows'))
        guard.snapshot()
        successful = True
    except Exception:
        (root / 'failure.txt').write_text(traceback.format_exc())
        raise
    finally:
        if guard is not None:
            guard.close()
        for p in children:
            stop(p)
        phases.close()
        log.close()
        save(root / 'status.json', {'complete': successful})
        action('session-quit', skip_confirmation=True)


def percentile(values, fraction):
    if not values:
        return None
    values = sorted(values)
    return values[min(len(values)-1, math.ceil(len(values)*fraction)-1)]


def report(root):
    contamination = root / 'contamination.json'
    contaminated = contamination.exists()
    frames = []
    for file in (root / 'metrics').glob('frames-*.csv'):
        with file.open() as stream:
            frames.extend(dict((k, int(v)) for k, v in row.items()) for row in csv.DictReader(stream))
    presents = []
    for file in (root / 'metrics').glob('presents-*.csv'):
        with file.open() as stream:
            presents.extend(dict((k, int(v)) for k, v in row.items()) for row in csv.DictReader(stream))
    frames.sort(key=lambda s: s['start_ns'])
    phases = [json.loads(line) for line in (root / 'phases.jsonl').read_text().splitlines()]
    rows = []
    for phase in phases:
        samples = [s for s in frames if phase['start_ns'] <= s['start_ns'] < phase['end_ns']]
        presented = sorted((s for s in presents if phase['start_ns'] <= s['received_ns'] < phase['end_ns'] and s['presented']), key=lambda s: s['received_ns'])
        intervals = [(b['present_ns']-a['present_ns'])/1e6 for a, b in zip(presented, presented[1:]) if b['present_ns'] > a['present_ns']]
        prior = [s for s in frames if s['start_ns'] < phase['start_ns']]
        memory_samples = samples + prior[-1:]
        elapsed = (phase['end_ns'] - phase['start_ns']) / 1e9
        row = {k: phase[k] for k in ('mode', 'scale', 'count', 'repeat', 'workload', 'late_ticks')}
        row.update(frames=len(samples), frames_per_second=len(samples)/elapsed,
                   cpu_percent=100*(phase['cpu_after']['cpu_seconds']-phase['cpu_before']['cpu_seconds'])/elapsed,
                   rss_bytes=phase['cpu_after']['rss_bytes'], failed_commits=sum(not s['commit_ok'] for s in samples),
                   missing_timers=sum(s['render_complete_ns'] < 0 for s in samples),
                   peak_buffer_bytes=max((s['scratch_bytes']+s['cache_bytes'] for s in memory_samples), default=None),
                   allocations=max((s['allocations'] for s in samples), default=0)-min((s['allocations'] for s in memory_samples), default=0) if samples else 0,
                   presentations=len(presented), presentation_interval_p95_ms=percentile(intervals, .95))
        for metric in ('cpu_build_ns', 'cpu_submit_ns', 'render_complete_ns'):
            values = [s[metric]/1e6 for s in samples if s[metric] >= 0]
            for label, fraction in (('median', .5), ('p95', .95), ('p99', .99)):
                row[metric.removesuffix('_ns')+'_'+label+'_ms'] = percentile(values, fraction)
        stage_samples = [s for s in samples if s.get('stage_valid') == 1]
        row['stage_timed_frames'] = len(stage_samples)
        row['missing_stage_timers'] = len(samples) - len(stage_samples) if phase.get('stage_timings') else None
        for stage in STAGES:
            values = [s[stage+'_ns']/1e6 for s in stage_samples]
            for label, fraction in (('median', .5), ('p95', .95), ('p99', .99)):
                row[stage+'_'+label+'_ms'] = percentile(values, fraction)
            row[stage+'_calls_per_frame'] = (sum(s[stage+'_calls'] for s in stage_samples)/len(stage_samples)
                                             if stage_samples else None)
        row['timing_available'] = any(s['render_complete_ns'] >= 0 for s in samples)
        row['contaminated'] = contaminated
        row['valid'] = not contaminated and row['failed_commits'] == 0 and (phase['workload'] == 'idle' or bool(samples))
        if phase['workload'] == 'scroll' and phase.get('scroll_acknowledgements', 0) == 0:
            row['valid'] = False
        if phase['mode'] != 'off' and phase['workload'] != 'idle' and not row['peak_buffer_bytes']:
            row['valid'] = False
        rows.append(row)
    save(root / 'summary.json', rows)
    with (root / 'summary.csv').open('w') as out:
        if rows:
            writer = csv.DictWriter(out, fieldnames=list(rows[0]))
            writer.writeheader(); writer.writerows(rows)
    complete = (root / 'status.json').exists() and json.loads((root / 'status.json').read_text())['complete']
    verdict = 'INVALID (unexpected clients)' if contaminated else ('COMPLETE' if complete else 'INCOMPLETE')
    print(f'{verdict}: {len(rows)} phases; results: {root}')
    print('mode          scale windows workload frames CPU% build-p95-ms complete-p95-ms buffers-MiB')
    for r in rows:
        fmt = lambda value: 'n/a' if value is None else f'{value:.3f}'
        print(f'{r["mode"]:13} {r["scale"]:5} {r["count"]:7} {r["workload"]:8} {r["frames"]:6} {r["cpu_percent"]:5.1f} '
              f'{fmt(r["cpu_build_p95_ms"]):>12} {fmt(r["render_complete_p95_ms"]):>15} '
              f'{fmt(None if r["peak_buffer_bytes"] is None else r["peak_buffer_bytes"]/2**20):>11}')
    if any(r['workload'] != 'idle' and not r['timing_available'] for r in rows):
        print('WARNING: some active phases have no valid completion timers; do not infer GPU cost from them.')
    if any(p.get('stage_timings') for p in phases):
        print('\nGPU timeline stage medians (ms); backdrop includes blur/material/composite, do not add it to them.')
        print('mode          scale workload backdrop     blur material composite backdrop-calls/frame')
        for r in rows:
            if r['workload'] == 'idle':
                continue
            values = [r[s+'_median_ms'] for s in STAGES] + [r['backdrop_calls_per_frame']]
            print(f'{r["mode"]:13} {r["scale"]:5} {r["workload"]:8} ' + ' '.join(f'{fmt(v):>8}' for v in values))
        if any(r['missing_stage_timers'] for r in rows):
            print('WARNING: missing stage samples; check missing_stage_timers before drawing stage-cost conclusions.')
        print('Stage queries add overhead. Compare with a run without --stage-timings for end-to-end cost.')
    print('Completion timing includes CPU submission and GPU completion; it is NOT pure GPU busy time.\n'
          'Buffer bytes are renderer scratch/cache payload only. Idle zero frames is expected.\n'
          'Headless results validate the runner; physical TTY results are needed for display performance.')
    return complete and bool(rows) and all(r['valid'] for r in rows)


def compositor(root):
    opts = json.loads((root/'options.json').read_text())
    binary = Path(opts.get('build_dir', REPO/'build-debug'))/'umbriel'
    env = dict(os.environ, UMBRIEL_BENCHMARK_DIR=str(root / 'metrics'), UMBRIEL_BENCHMARK_PID=str(os.getpid()),
               UMBRIEL_BENCHMARK_STAGES='1' if opts.get('stage_timings') else '0',
               XDG_STATE_HOME=str(root / 'state'))
    with (root / 'compositor.log').open('a') as log:
        os.dup2(log.fileno(), 1)
        os.dup2(log.fileno(), 2)
    command = shlex.join([sys.executable, str(Path(__file__).resolve()), 'session', str(root)])
    os.execve(binary, [str(binary), '-c', str(root / 'initial.toml'), '-s', command], env)


def isolated_environment(runtime, headless=False):
    # Keep the system bus and login/seat identity for physical DRM device access.
    # Remove every route to the host user manager and inherited display sockets.
    removed = {'WAYLAND_DISPLAY', 'WAYLAND_SOCKET', 'DISPLAY', 'UMBRIEL_SOCKET',
               'DBUS_SESSION_BUS_ADDRESS', 'DBUS_STARTER_ADDRESS', 'DBUS_STARTER_BUS_TYPE',
               'NOTIFY_SOCKET', 'SYSTEMD_EXEC_PID', 'MANAGERPID', 'INVOCATION_ID',
               'DINIT_SOCKET_PATH', 'UMBRIEL_DINIT_READY_FD', 'LISTEN_PID', 'LISTEN_FDS',
               'LISTEN_FDNAMES', 'WLR_BACKENDS', 'WLR_HEADLESS_OUTPUTS'}
    env = {k: v for k, v in os.environ.items() if k not in removed}
    env.update(XDG_RUNTIME_DIR=runtime, WLR_BACKENDS='headless' if headless else 'drm,libinput')
    if headless:
        env.update(DBUS_SYSTEM_BUS_ADDRESS=f'unix:path={runtime}/no-bus',
                   WLR_HEADLESS_OUTPUTS='1', WLR_LIBINPUT_NO_DEVICES='1')
    return env


def isolated_session(root, headless=False):
    # Do not call start-umbriel: that intentionally activates graphical-session.target.
    with tempfile.TemporaryDirectory(prefix='umbriel-bench-', dir=os.environ.get('XDG_RUNTIME_DIR')) as runtime:
        env = isolated_environment(runtime, headless)
        process = subprocess.Popen([sys.executable, __file__, 'compositor', str(root)],
                                   env=env, start_new_session=True)
        previous = {sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)}
        def interrupted(signum, frame):
            raise InterruptedError(f'Benchmark interrupted by signal {signum}')
        for sig in previous:
            signal.signal(sig, interrupted)
        try:
            deadline = time.monotonic() + 180 if headless else math.inf
            while process.poll() is None:
                if time.monotonic() > deadline or (root/'failure.txt').exists():
                    raise RuntimeError(f'Benchmark failed or timed out; see {root}')
                time.sleep(.2)
        finally:
            for sig in previous:
                signal.signal(sig, signal.SIG_IGN)
            try:
                os.killpg(process.pid, signal.SIGTERM)
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()
            except ProcessLookupError:
                process.wait()
            finally:
                for sig, handler in previous.items():
                    signal.signal(sig, handler)
        if process.returncode:
            raise RuntimeError(f'Compositor failed ({process.returncode}); see {root}/compositor.log')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('prepare', 'compositor', 'session', 'report', 'smoke', 'tty'))
    parser.add_argument('results', type=Path)
    parser.add_argument('--profile', choices=('realistic', 'synthetic'), default='realistic')
    parser.add_argument('--build-dir', type=Path, default=REPO/'build-benchmark')
    parser.add_argument('--wallpaper', help='Static image override; otherwise use the current Papers selection')
    parser.add_argument('--size', default='640x400')
    parser.add_argument('--counts', default='1', help='Number of foreground glass windows; >1 is an explicit stress test')
    parser.add_argument('--scales', default='1,1.25')
    parser.add_argument('--seconds', type=float, default=3)
    parser.add_argument('--warmup', type=float, default=1)
    parser.add_argument('--repeats', type=int, default=2)
    parser.add_argument('--hz', type=int, default=60)
    parser.add_argument('--output')
    parser.add_argument('--captures', action='store_true')
    parser.add_argument('--stage-timings', action='store_true', help='Opt-in asynchronous GPU timestamps per rendering stage')
    parser.add_argument('--modes', default=','.join(MODES), help='Comma-separated selection from: '+','.join(MODES))
    args = parser.parse_args()
    root = args.results.resolve()
    if args.command == 'session':
        session(root)
    elif args.command == 'compositor':
        compositor(root)
    elif args.command == 'tty':
        isolated_session(root)
    elif args.command == 'report':
        return 0 if report(root) else 1
    else:
        args.build_dir = args.build_dir.resolve()
        binary = args.build_dir/'umbriel'
        width, height = map(int, args.size.split('x'))
        opts = vars(args) | dict(width=width, height=height, counts=list(map(int, args.counts.split(','))), scales=list(map(float, args.scales.split(','))))
        del opts['results']
        opts['build_dir'] = str(args.build_dir)
        opts['modes'] = args.modes.split(',')
        if len(set(opts['modes'])) != len(opts['modes']) or any(m not in MODES for m in opts['modes']):
            parser.error('--modes must be a nonempty selection of distinct supported modes')
        if min(width, height, args.seconds, args.warmup, args.repeats, args.hz, *opts['counts'], *opts['scales']) <= 0:
            parser.error('Sizes, counts, scales and durations must be positive')
        for executable in (binary, args.build_dir/'tests/unmap-client', args.build_dir/'tests/layer-client'):
            if not os.access(executable, os.X_OK):
                parser.error(f'Build required: {executable}; see tools/glass-benchmark.md')
        build_options = args.build_dir/'meson-info/intro-buildoptions.json'
        options = {v['name']: v['value'] for v in json.loads(build_options.read_text())}
        if args.profile == 'realistic' and options.get('optimization') == '0':
            parser.error('The realistic profile requires an optimized build')
        wallpaper = None
        if args.profile == 'realistic':
            try:
                wallpaper, opts['output'] = selected_wallpaper(args.wallpaper, args.output)
            except (OSError, ValueError, KeyError) as error:
                parser.error(f'Cannot select wallpaper: {error}; use --wallpaper PATH')
            if not wallpaper.is_file():
                parser.error(f'Missing wallpaper: {wallpaper}')
        root.mkdir(parents=True, exist_ok=False)
        (root/'metrics').mkdir()
        if wallpaper is not None:
            subprocess.run(['magick', str(wallpaper)+'[0]', '-auto-orient', '-colorspace', 'sRGB', 'PNG32:'+str(root/'wallpaper.png')], check=True)
            opts['wallpaper'] = dict(source=str(wallpaper), source_sha256=sha256(wallpaper),
                                     png_sha256=sha256(root/'wallpaper.png'), fit='cover')
        if args.command == 'smoke':
            opts['output'] = None
        save(root/'options.json', opts)
        save(root/'build.json', {'commit': subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=REPO, text=True).strip(),
                                'binary_mtime_ns': binary.stat().st_mtime_ns, 'uname': list(os.uname()),
                                'backend': 'headless' if args.command == 'smoke' else 'TTY'})
        if build_options.exists():
            save(root/'build-options.json', json.loads(build_options.read_text()))
        save(root/'sha256.json', {str(file): sha256(file)
                                 for file in (binary, args.build_dir/'tests/layer-client', args.build_dir/'tests/unmap-client', Path(__file__).resolve(), REPO/'examples/effects/backdrop/glass/shader.glsl', REPO/'tests/fixtures/glass/frosting-only.glsl')})
        (root/'shader.glsl').write_bytes((REPO/'examples/effects/backdrop/glass/shader.glsl').read_bytes())
        (root/'frosting-only.glsl').write_bytes((REPO/'tests/fixtures/glass/frosting-only.glsl').read_bytes())
        (root/'benchmark-driver.py').write_bytes(Path(__file__).read_bytes())
        (root/'working-tree.diff').write_bytes(subprocess.check_output(['git', 'diff'], cwd=REPO))
        (root/'initial.toml').write_text(config('off', shader=root/'shader.glsl'))
        subprocess.run([binary, 'config', 'validate', '-c', str(root/'initial.toml')], check=True)
        if args.command == 'smoke':
            isolated_session(root, headless=True)
            return 0 if report(root) else 1
        print(root)
    return 0


if __name__ == '__main__':
    sys.exit(main())
