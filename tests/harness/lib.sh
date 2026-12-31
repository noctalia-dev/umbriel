# Helpers shared by harness checks. A check sources it with: source "$UMBRIEL_HARNESS_LIB"

# Runs the pointer helper through a sequence and holds the resulting input state (a pressed button, a held modifier)
# until pointer_release: pointer_hold <width> <height> <command>... [-- <command>...]. It returns once every command
# before `--` has been processed; the commands after `--` run on release. One hold at a time.
pointer_hold() {
  local width=$1 height=$2
  shift 2
  local -a before=()
  while (($# > 0)) && [[ $1 != -- ]]; do
    before+=("$1")
    shift
  done
  (($# > 0)) && shift
  local fifo=$UMBRIEL_RUNTIME_DIR/pointer-hold.fifo
  POINTER_HOLD_LOG=$UMBRIEL_RUNTIME_DIR/pointer-hold.log
  rm -f "$fifo"
  mkfifo "$fifo"
  "$UMBRIEL_POINTER_CLIENT" "$width" "$height" "${before[@]}" mark held hold "$@" < "$fifo" > "$POINTER_HOLD_LOG" 2>&1 &
  POINTER_HOLD_PID=$!
  exec {POINTER_HOLD_FD}> "$fifo"
  for _ in $(seq 200); do
    grep -q '^held$' "$POINTER_HOLD_LOG" && return 0
    sleep 0.025
  done
  echo "the pointer helper never reached its hold: $(< "$POINTER_HOLD_LOG")"
  return 1
}

# Several holds in one run: put `mark <label> hold` among the commands after `--`, and pointer_step <label> runs the
# helper on to that hold.
pointer_step() {
  echo >&"$POINTER_HOLD_FD"
  for _ in $(seq 200); do
    grep -q "^$1\$" "$POINTER_HOLD_LOG" && return 0
    sleep 0.025
  done
  echo "the pointer helper never reached $1: $(< "$POINTER_HOLD_LOG")"
  return 1
}

# Runs the remaining commands after `--` and waits for the helper to exit.
pointer_release() {
  echo >&"$POINTER_HOLD_FD"
  exec {POINTER_HOLD_FD}>&-
  wait "$POINTER_HOLD_PID"
}

# The window observer suffixes its enter with the held-key count, so events are matched as line prefixes.
events() {
  local count
  count=$(grep -c "^$2" "$1" 2>/dev/null) || true
  echo "${count:-0}"
}

await_events() {
  local file=$1 event=$2 expected=$3 label=${4:-$1}
  for _ in $(seq 60); do
    (($(events "$file" "$event") >= expected)) && return 0
    sleep 0.1
  done
  echo "timed out waiting for $expected '$event' on $label: $(tr '\n' '|' < "$file")"
  return 1
}

# Waits for at least $3 lines matching $2 in $1, then returns. Poll step is $4 (default 0.1s), matching
# await_events; a check whose waits are tight under parallel stress passes a shorter step.
await_lines() {
  local file=$1 pattern=$2 expected=$3 step=${4:-0.1}
  for _ in $(seq 60); do
    (($(events "$file" "$pattern") >= expected)) && return 0
    sleep "$step"
  done
  echo "timed out waiting for $expected '$pattern' in $file: $(tr '\n' '|' < "$file")"
  return 1
}

# Shared fixture for live workspace reveal checks.
workspace_reveal_config() {
  cp "$UMBRIEL_REPO/examples/effects/animation/workspace_wipe/shader.glsl" "$UMBRIEL_RUNTIME_DIR/wipe.glsl"
  cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = true
[animation.windows_in]
enabled = false
[animation.windows_out]
enabled = false
[animation.windows_move]
enabled = false
[animation.workspaces]
style = "reveal"
effect = "wipe"
duration_ms = 1000
curve = "linear"
[effects.preset.wipe]
kind = "animation"
shader = "wipe.glsl"
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
CONFIG
}

# Builds the matrix-shaper ICC v2 display profile the color checks pin: Display-P3-like colorants with a gamma 1.8 TRC
# (the default), wide enough to desaturate pure red under "srgb" and far enough from any named curve to exercise the
# panel's sampled-curve path. A third argument selects another gamma: 2.2 makes the profile usable for client
# create_icc, which accepts only curves the renderer paints exactly (sRGB and gamma 2.2), and 1.8 there proves the
# refusal. The optional fourth argument "sampled" writes a tabulated TRC that is no power at all (a 1.6/2.4 mix), the
# state in which only the profile states the curve. The optional second argument inflates the file with a 'pad ' tag of
# that many MiB, kept inside the profile so the header size and the tag table still describe the whole file: clients
# must budget retained bytes for the file exactly as received. Shape "lut" adds two-way display LUTs.
# The optional fifth argument "vcgt" adds a calibration ramp with distinct channel gains.
write_icc_matrix_profile() {
  local path=$1 pad_mib=${2:-0} gamma=${3:-1.8} shape=${4:-gamma} calibration=${5:-}
  python3 - "$path" "$pad_mib" "$gamma" "$shape" "$calibration" <<'PY'
import itertools
import struct
import sys


def s15(value):
    return struct.pack('>i', round(value * 65536))


def xyz(x, y):
    return (x / y, 1.0, (1.0 - x - y) / y)


def inv3(m):
    det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6])
    return [
        (m[4] * m[8] - m[5] * m[7]) / det,
        (m[2] * m[7] - m[1] * m[8]) / det,
        (m[1] * m[5] - m[2] * m[4]) / det,
        (m[5] * m[6] - m[3] * m[8]) / det,
        (m[0] * m[8] - m[2] * m[6]) / det,
        (m[2] * m[3] - m[0] * m[5]) / det,
        (m[3] * m[7] - m[4] * m[6]) / det,
        (m[1] * m[6] - m[0] * m[7]) / det,
        (m[0] * m[4] - m[1] * m[3]) / det,
    ]


def mulv(a, v):
    return [a[i * 3] * v[0] + a[i * 3 + 1] * v[1] + a[i * 3 + 2] * v[2] for i in range(3)]


def mul(a, b):
    return [sum(a[i * 3 + k] * b[k * 3 + j] for k in range(3)) for i in range(3) for j in range(3)]


def lut16(convert):
    grid = 17
    identity = b''.join(s15(int(i % 4 == 0)) for i in range(9))
    curves = struct.pack('>2H', 0, 65535) * 3
    table = bytearray()
    for values in itertools.product(range(grid), repeat=3):
        rgb = [value / (grid - 1) for value in values]
        table += struct.pack('>3H', *(round(min(1, max(0, value)) * 65535) for value in convert(rgb)))
    return b'mft2' + b'\0' * 4 + bytes((3, 3, grid, 0)) + identity + struct.pack('>2H', 2, 2) + curves + table + curves


def bradford_adapt(frm, to):
    brad = [0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296]
    scale = [t / f for t, f in zip(mulv(brad, to), mulv(brad, frm))]
    return mul(
        inv3(brad),
        mul([scale[0], 0.0, 0.0, 0.0, scale[1], 0.0, 0.0, 0.0, scale[2]], brad),
    )


primaries = {
    'rXYZ': (0.680, 0.320),
    'gXYZ': (0.265, 0.690),
    'bXYZ': (0.150, 0.060),
    'wtpt': (0.3127, 0.3290),
}
# Spec-correct layout: unit-luminance columns scaled so the three colorants sum
# exactly to the declared white, written PCS-relative (Bradford-adapted to D50)
# beside a measured wtpt tag, the v2 display-profile shape. A parser that
# recovers the measured colorimetry therefore reports the xy values above.
columns = {name: xyz(*xy) for name, xy in primaries.items()}
white = columns['wtpt']
unit = [columns['rXYZ'], columns['gXYZ'], columns['bXYZ']]
weights = mulv(inv3([unit[j][i] for i in range(3) for j in range(3)]), white)
to_pcs = bradford_adapt(white, (0.9642, 1.0, 0.8249))
blobs = {}
colorants = []
for index, name in enumerate(('rXYZ', 'gXYZ', 'bXYZ')):
    column = mulv(to_pcs, [weights[index] * value for value in unit[index]])
    colorants.append(column)
    blobs[name.encode()] = b'XYZ ' + b'\0' * 4 + s15(column[0]) + s15(column[1]) + s15(column[2])
blobs[b'wtpt'] = b'XYZ ' + b'\0' * 4 + s15(white[0]) + s15(white[1]) + s15(white[2])
if sys.argv[4] == 'sampled':
    # Tabulated curv: 1024 samples of 0.5*x^1.6 + 0.5*x^2.4, monotone with no power.
    samples = [0.5 * (i / 1023) ** 1.6 + 0.5 * (i / 1023) ** 2.4 for i in range(1024)]
    curve = b'curv' + b'\0' * 4 + struct.pack('>I', len(samples))
    curve += struct.pack('>1024H', *[round(value * 65535) for value in samples])
else:
    curve = b'curv' + b'\0' * 4 + struct.pack('>I', 1) + struct.pack('>H', round(float(sys.argv[3]) * 256))
for name in ('rTRC', 'gTRC', 'bTRC'):
    blobs[name.encode()] = curve
if sys.argv[4] == 'lut':
    # ICC v2 LUT16 encodes the PCS XYZ channels in 1.15 fixed point.
    matrix = [colorants[j][i] for i in range(3) for j in range(3)]
    inverse = inv3(matrix)
    gamma = float(sys.argv[3])
    to_xyz = lut16(lambda rgb: [value / 2 for value in mulv(matrix, [v ** gamma for v in rgb])])
    to_rgb = lut16(lambda pcs: [max(0, v) ** (1 / gamma) for v in mulv(inverse, [v * 2 for v in pcs])])
    blobs.update({b'A2B0': to_xyz, b'A2B1': to_xyz, b'B2A0': to_rgb, b'B2A1': to_rgb})
if sys.argv[5] == 'vcgt':
    ramp = [round(i * 257 * gain) for gain in (0.75, 0.625, 0.5) for i in range(256)]
    blobs[b'vcgt'] = b'vcgt' + b'\0' * 4 + struct.pack('>I3H768H', 0, 3, 256, 2, *ramp)
pad_mib = int(sys.argv[2])
if pad_mib > 0:
    blobs[b'pad '] = b'pad ' + b'\0' * (pad_mib * 1024 * 1024)

order = sorted(blobs)
unique = []
offsets = {}
cursor = 128 + 4 + 12 * len(order)
for name in order:
    blob = blobs[name]
    if blob not in unique:
        unique.append(blob)
        offsets[blob] = cursor
        cursor += len(blob)
        cursor += (-cursor) % 4

header = bytearray(128)
struct.pack_into('>I', header, 0, cursor)
header[4:8] = b'lcms'
struct.pack_into('>I', header, 8, 0x02400000)
header[12:16] = b'mntr'
header[16:20] = b'RGB '
header[20:24] = b'XYZ '
header[36:40] = b'acsp'
header[40:44] = b'APPL'
header[68:80] = s15(0.9642) + s15(1.0) + s15(0.8249)
header[80:84] = b'lcms'

out = bytearray(header)
out += struct.pack('>I', len(order))
for name in order:
    blob = blobs[name]
    out += name + struct.pack('>II', offsets[blob], len(blob))
for blob in unique:
    out += blob
    out += b'\0' * ((-len(out)) % 4)
assert len(out) == cursor

with open(sys.argv[1], 'wb') as handle:
    handle.write(out)
print(' '.join(f'{value:.6g}' for name in ('rXYZ', 'gXYZ', 'bXYZ', 'wtpt') for value in primaries[name]))
PY
}

# The tf_power a curve-only profile must advertise: the u8Fixed8 gamma stored in
# its TRC tags, restated in the protocol's ten-thousandths. Fails unless all
# three TRCs share one gamma, so a fixture edit cannot silently weaken a pin.
icc_curve_tf_power() {
  python3 - "$1" <<'PY'
import struct
import sys

data = open(sys.argv[1], 'rb').read()
count = struct.unpack_from('>I', data, 128)[0]
tags = {}
for index in range(count):
    name, offset, size = struct.unpack_from('>4sII', data, 132 + 12 * index)
    tags[name] = data[offset:offset + size]
curves = set()
for name in (b'rTRC', b'gTRC', b'bTRC'):
    curve = tags[name]
    assert curve[:4] == b'curv' and struct.unpack_from('>I', curve, 8)[0] == 1, name
    curves.add(struct.unpack_from('>H', curve, 12)[0])
assert len(curves) == 1, curves
print(round(curves.pop() / 256 * 10000))
PY
}

# Query a mapped window by its exact title; wait for it before reading its state.
window_by_title() { "$UMBRIEL" windows --json | jq -ce --arg title "$1" '.[] | select(.title == $title)'; }
await_window() {
  for _ in $(seq 100); do
    window_by_title "$1" > /dev/null && return
    sleep 0.025
  done
  echo "missing window: $1"; return 1
}
await_window_closed() {
  for _ in $(seq 100); do
    window_by_title "$1" > /dev/null || return 0
    sleep 0.025
  done
  echo "window still open: $1"; return 1
}

# settle refuses while an animation runs on the frozen clock, so advance until it relaxes.
settle_frozen() {
  for _ in $(seq 40); do
    "$UMBRIEL" clock-advance 50 > /dev/null
    if "$UMBRIEL" settle > /dev/null 2>&1; then
      return 0
    fi
  done
  "$UMBRIEL" settle > /dev/null
}

# The border timeline rule_enabled_border_config() writes. assert_rule_enabled_border_effect() advances by it, so the
# configured duration and the sampled instant cannot drift apart.
rule_enabled_border_duration_ms=5000

# Shared fixture for the rule-enabled border checks: [animation.border] disabled with a shader configured, a target whose
# rule enables that animation at $1 ("true" or "false"), and a peer to move focus to. Both windows float at fixed
# positions so rule_enabled_border_rgb() samples the target's 4px top border strip.
rule_enabled_border_config() {
  local enabled=${1:-true}
  cat > "$UMBRIEL_RUNTIME_DIR/border_inherit_red.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }
GLSL
  cat >> "$UMBRIEL_CONFIG" <<CONFIG
[colors]
backdrop = "#000000FF"
[appearance]
border_width = 4
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[animation]
enabled = true
duration_ms = $rule_enabled_border_duration_ms
curve = "linear"
[animation.border]
enabled = false
effect = "border_inherit_red"
[animation.windows_in]
enabled = false
[animation.windows_out]
enabled = false
[animation.windows_move]
enabled = false
[animation.dim_unfocused]
enabled = false
[effects.preset.border_inherit_red]
kind = "animation"
shader = "border_inherit_red.glsl"
[[window_rule]]
match.title = "^border-target\$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 100, y = 180, anchor = "top_left" }
animation.border.enabled = $enabled
[[window_rule]]
match.title = "^border-peer\$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 760, y = 180, anchor = "top_left" }
CONFIG
}

# Spawns the two floating clients rule_enabled_border_config() positions.
spawn_rule_enabled_border_windows() {
  local title
  for title in border-target border-peer; do
    FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" "$title" 400 240 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
    await_window "$title"
  done
}

# Mean colour of border-target's 4px top border strip, which the fixture places at x=100 y=180, 400x240.
rule_enabled_border_rgb() {
  grim "$UMBRIEL_RUNTIME_DIR/border.png"
  "$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/border.png" mean "40x4+280+177" | awk '{ print $1, $2, $3 }'
}

# Drive the scenario both border checks assert on and check the result: focus border-target so its border settles on the
# focused colour, advance past the border timeline, then move focus to border-peer and require the target's top border to
# show the fixture's shader red halfway through the animation away. Animation time only moves by clock-advance. The first
# argument names what the caller expected, so a failure says which case broke.
assert_rule_enabled_border_effect() {
  local red green blue
  "$UMBRIEL" clock-freeze
  "$UMBRIEL" msg window-focus "$(window_by_title border-target | jq -r .id)" > /dev/null
  "$UMBRIEL" clock-advance "$rule_enabled_border_duration_ms"
  "$UMBRIEL" msg window-focus "$(window_by_title border-peer | jq -r .id)" > /dev/null
  "$UMBRIEL" clock-advance "$((rule_enabled_border_duration_ms / 2))"
  read -r red green blue <<< "$(rule_enabled_border_rgb)"
  if ! ((red > 200 && green < 40 && blue < 40)); then
    echo "$1: rgb=$red $green $blue"
    return 1
  fi
}

# Compare mean RGB with three levels of tolerance for framebuffer rounding.
assert_region_rgb() {
  local frame=$1 region=$2 er=$3 eg=$4 eb=$5 label=${6:-$1:$2} r g b
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$frame" mean "$region")
  if (( r < er - 3 || r > er + 3 || g < eg - 3 || g > eg + 3 || b < eb - 3 || b > eb + 3 )); then
    echo "$label: got $r $g $b, expected $er $eg $eb"
    return 1
  fi
}

# Plain colours make capture pixels independent of decorations and animation.
capture_config() {
  cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.title_bar]
mode = "off"
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false
CONFIG
}

# Two repaintable windows under an opaque magenta window. FDs 8/9 control
# the lower clients; each check supplies its own layout and protection rules.
capture_clients() {
  mkfifo "$UMBRIEL_RUNTIME_DIR/left" "$UMBRIEL_RUNTIME_DIR/right"
  exec 8<> "$UMBRIEL_RUNTIME_DIR/left"
  exec 9<> "$UMBRIEL_RUNTIME_DIR/right"
  REPAINT_ON_STDIN=1 FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF00FF00 \
    "$UMBRIEL_UNMAP_CLIENT" left "$1" "$1" <&8 > "$UMBRIEL_RUNTIME_DIR/left.log" 2>&1 &
  await_window left
  REPAINT_ON_STDIN=1 FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF0000FF \
    "$UMBRIEL_UNMAP_CLIENT" right "$1" "$1" <&9 > "$UMBRIEL_RUNTIME_DIR/right.log" 2>&1 &
  await_window right
  OPAQUE_BUFFER=1 FOLLOW_CONFIGURES=1 FILL_COLOR=0xFFFF00FF \
    "$UMBRIEL_UNMAP_CLIENT" protected 1280 720 > "$UMBRIEL_RUNTIME_DIR/protected.log" 2>&1 &
  await_window protected
}

# Save the frame for subsequent colour/geometry assertions as well.
capture_assert_hidden() {
  grim "$1"
  local count
  count=$("$UMBRIEL_PIXEL_PROBE" "$1" count 'r>0.9&&b>0.9&&g<0.1')
  [[ $count == 0 ]] || { echo "protected pixels leaked: $count"; return 1; }
}

# Toggle the first block_capture key, which a check gives the rule under test.
# Later rules stay unchanged so feedback tests can keep another owner protected throughout.
capture_set_protection() {
  sed -i "0,/^block_capture = /s/^block_capture = .*/block_capture = $1/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
}
