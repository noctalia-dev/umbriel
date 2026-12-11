# Glass references

`lysec-original.glsl` is the exact supplied 80-body/24-rim shader, copied without edits from `/tmp/umbriel-glass-reference/lysec-original.glsl`. Its internal corner radius is 36; comparisons deliberately preserve this even though the compositor clips every variant with the same radius of 10.

`initial-prototype.glsl` preserves our first native-blur material before the rounded-bevel revision. It mixes up to 18% raw backdrop into the rim and uses approximately five logical pixels of displacement. `tests/glass/bevel.sh` compares it against the current demonstration shader; it is distinct from the exact supplied reference.

`rounded-prototype.glsl` preserves the stronger rounded bevel before its corner transition was smoothed. Set `GLASS_BEFORE_SHADER=tests/fixtures/glass/rounded-prototype.glsl GLASS_BEFORE_PADDING=32` when running `tests/glass/bevel.sh` to compare the corner revision.

The three `fragment-*.glsl` files are the supplied Liquid Glass Studio source at [36e8ef2](https://github.com/iyinchao/liquid-glass-studio/tree/36e8ef2). Studio computes Gaussian weights with sigma = radius / 3 and normalizes their sum; the benchmark implements those two dense passes at radius 72, both full resolution and with radius 36 at half resolution. It does not claim to reproduce Studio's entire interactive demo.

Copyright (c) 2024 Charles Yin. MIT; see [LICENSE](LICENSE). The supplied adaptation and demonstration shader carry the full notice too.
