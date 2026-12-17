#!/usr/bin/env python3
"""Measure bounded material chains; optionally compare a preserved old fixture."""
import argparse
import csv
import os
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('output', type=Path)
parser.add_argument('--baseline', type=Path)
parser.add_argument('--binary', type=Path, default=Path('build-debug/umbrielfx/umbrielfx-glass-test'))
parser.add_argument('--frames', type=int, default=200)
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=True)
glass = 'examples/effects/backdrop/glass/shader.glsl'
split = 'examples/effects/backdrop/glass-multipass/'
cases = [('single', args.binary, glass, 1, None),
         ('split', args.binary, split + 'refract.glsl', 2, split + 'finish.glsl'),
         ('identity4', args.binary, glass, 4, None),
         ('identity8', args.binary, glass, 8, None)]
if args.baseline:
    cases.insert(0, ('before', args.baseline, glass, 1, None))
with (args.output / 'timings.csv').open('w') as stream:
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(['case', 'round', 'shader', 'width', 'height', 'scale', 'transform',
                     'pattern', 'median_ms', 'p95_ms', 'scratch_bytes', 'cache_bytes'])
    for repeat in range(2):
        for width, height in [(640, 400), (960, 600), (1440, 900)]:
            for name, binary, shader, passes, tail in (cases if repeat == 0 else reversed(cases)):
                stem = f'{name}-{width}-{height}-{repeat}'
                env = os.environ.copy()
                for key in ['UMBRIEL_MATERIAL_TAIL', 'UMBRIEL_MATERIAL_PASSES', 'UMBRIEL_GLASS_VERIFY']:
                    env.pop(key, None)
                env.update(UMBRIEL_GLASS_OUTPUT='1920x1080', UMBRIEL_GLASS_INPUT='1',
                           UMBRIEL_MATERIAL_PASSES=str(passes))
                if tail:
                    env['UMBRIEL_MATERIAL_TAIL'] = tail
                result = subprocess.run([str(binary.resolve()), shader, str(width), str(height),
                                         '1', '0', '2', str(args.output / (stem + '.ppm')), str(args.frames)],
                                        env=env, text=True, capture_output=True)
                (args.output / (stem + '.log')).write_text(result.stderr)
                result.check_returncode()
                row = next(csv.reader([result.stdout.strip()]))
                writer.writerow([name, repeat, *row])
                stream.flush()
                print(stem, 'median', row[6], 'p95', row[7], flush=True)
