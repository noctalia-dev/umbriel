#!/usr/bin/env python3
"""Create lossless PNG captures/contact sheets and a compact CSV summary (Pillow)."""
import csv
import json
import sys
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageStat

root = Path(sys.argv[1])
for path in root.glob('*.ppm'):
    with Image.open(path) as image:
        image.save(path.with_suffix('.png'))

# Fixed window geometry; retain the exact original shader's internal bevel.
width, height = 640, 400
sheet = Image.new('RGB', (3 * width, 3 * (height + 26)), '#18191c')
draw = ImageDraw.Draw(sheet)
for row, pattern in enumerate(('Flat boundaries', 'Smooth gradient', 'Thin bright lines')):
    for col, kind in enumerate(('original', 'native', 'glass')):
        image = Image.open(root / f'{kind}-{width}-{row}.png')
        sheet.paste(image.crop((128, 128, 128 + width, 128 + height)), (col * width, row * (height + 26) + 26))
        draw.text((col * width + 8, row * (height + 26) + 7), f'{kind} | {pattern}', fill='white')
sheet.save(root / 'comparison.png')

# Compare full and half resolution dense Gaussian on the same padded crop.
groups = []
metrics = []
for pattern in range(3):
    full = Image.open(root / f'gaussian-source-640-{pattern}.ppm.gaussian-1.png')
    half = Image.open(root / f'gaussian-source-640-{pattern}.ppm.gaussian-2.png').resize(full.size, Image.Resampling.BILINEAR)
    # Exclude padding and filter boundaries. These are blur-only comparisons.
    box = (72, 72, 72 + width, 72 + height)
    delta = ImageChops.difference(full.crop(box), half.crop(box))
    stat = ImageStat.Stat(delta)
    metrics.append({'pattern': pattern, 'half_vs_full_gaussian_mean_absolute_rgb_codes': sum(stat.mean) / 3,
                    'maximum_rgb_code_difference': max(high for low, high in delta.getextrema())})
    groups.append((full.crop(box), half.crop(box)))
gaussian = Image.new('RGB', (2 * width, 3 * (height + 26)), '#18191c')
draw = ImageDraw.Draw(gaussian)
for row, pair in enumerate(groups):
    for col, image in enumerate(pair):
        gaussian.paste(image, (col * width, row * (height + 26) + 26))
        draw.text((col * width + 8, row * (height + 26) + 7), f'Gaussian {"full" if col == 0 else "half"} | pattern {row}', fill='white')
gaussian.save(root / 'gaussian-comparison.png')
(root / 'quality.json').write_text(json.dumps(metrics, indent=2) + '\n')
with (root / 'frames.csv').open() as file:
    rows = list(csv.DictReader(file))
for row in rows:
    if row['pattern'] == '0':
        print(row['shader'], row['width'], row['height'], row['median_ms'], row['p95_ms'], row['scratch_bytes'])
print(json.dumps(metrics, indent=2))
