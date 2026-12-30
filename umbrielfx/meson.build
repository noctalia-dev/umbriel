# umbrielfx is a hard fork of wlrfx/scenefx (MIT, see LICENSE), built as a
# static library rather than joined into the compositor's source lists: it is C
# compiled against wlroots' private struct layouts (-DWLR_PRIVATE=), and those
# flags must not leak into Umbriel's C++23 units.

cc = meson.get_compiler('c')

# dladdr, for the scene helper guard. Folded into libc since glibc 2.34.
umbrielfx_dl_dep = cc.find_library('dl', required: false)
umbrielfx_egl_dep = dependency('egl')
umbrielfx_gbm_dep = dependency('gbm')
umbrielfx_glesv2_dep = dependency('glesv2')
umbrielfx_math_dep = cc.find_library('m')
umbrielfx_rt_dep = cc.find_library('rt')

# Older EGL headers cannot express the dmabuf import and fence attributes
# fx_texture.c and egl.c rely on.
umbrielfx_eglext_version = cc.get_define(
  'EGL_EGLEXT_VERSION',
  dependencies: umbrielfx_egl_dep,
  prefix: '#include <EGL/eglext.h>',
).to_int()
if umbrielfx_eglext_version < 20210604
  error('umbrielfx requires EGL headers with EGL_EGLEXT_VERSION >= 20210604')
endif

umbrielfx_sources = files(
  'render/color.c',
  'render/egl.c',
  'render/egl_gbm.c',
  'render/pixel_format.c',
  'render/fx_renderer/fx_framebuffer.c',
  'render/fx_renderer/fx_offscreen_buffers.c',
  'render/fx_renderer/animation_history.c',
  'render/fx_renderer/fx_pass.c',
  'render/fx_renderer/lut_texture.c',
  'render/fx_renderer/pass/blur.c',
  'render/fx_renderer/pass/blur_chain.c',
  'render/fx_renderer/pass/capture.c',
  'render/fx_renderer/pass/cast_shadow.c',
  'render/fx_renderer/pass/color.c',
  'render/fx_renderer/pass/draw.c',
  'render/fx_renderer/pass/effect_composite.c',
  'render/fx_renderer/pass/effect_draw.c',
  'render/fx_renderer/pass/effect_light.c',
  'render/fx_renderer/pass/live_blur.c',
  'render/fx_renderer/pass/optimized_blur.c',
  'render/fx_renderer/pass/output_transform.c',
  'render/fx_renderer/pass/shapes.c',
  'render/fx_renderer/pass/shell.c',
  'render/fx_renderer/pass/targets.c',
  'render/fx_renderer/pass/texture.c',
  'render/fx_renderer/fx_renderer.c',
  'render/fx_renderer/fx_texture.c',
  'render/fx_renderer/effect_shader.c',
  'render/fx_renderer/pixel_format.c',
  'render/fx_renderer/shaders.c',
  'render/fx_renderer/tracy.c',
  'render/fx_renderer/util.c',
  'types/fx/blur_data.c',
  'types/fx/clipped_region.c',
  'types/linux_drm_syncobj.c',
  'types/output/output.c',
  'types/scene/background.c',
  'types/scene/blur_damage.c',
  'types/scene/border_effect.c',
  'types/scene/buffer_color.c',
  'types/scene/capture.c',
  'types/scene/capture_box.c',
  'types/scene/capture_policy.c',
  'types/scene/cast_shadow.c',
  'types/scene/clip.c',
  'types/scene/dim.c',
  'types/scene/direct_scanout.c',
  'types/scene/drag_icon.c',
  'types/scene/effect_damage.c',
  'types/scene/effects.c',
  'types/scene/fx_nodes.c',
  'types/scene/in_place_effects.c',
  'types/scene/input.c',
  'types/scene/layer_shell_v1.c',
  'types/scene/linked_node.c',
  'types/scene/live_blur_cache.c',
  'types/scene/output_color.c',
  'types/scene/output_effects.c',
  'types/scene/output_layout.c',
  'types/scene/output_pass.c',
  'types/scene/output_repeat.c',
  'types/scene/presentation.c',
  'types/scene/render_animation.c',
  'types/scene/render_capture.c',
  'types/scene/render_content.c',
  'types/scene/render_fx_nodes.c',
  'types/scene/scene_guard.c',
  'types/scene/subsurface_tree.c',
  'types/scene/surface.c',
  'types/scene/update.c',
  'types/scene/visibility.c',
  'types/scene/wlr_scene.c',
  'types/scene/workspace_render.c',
  'types/scene/xdg_shell.c',
  'util/array.c',
  'util/env.c',
  'util/matrix.c',
  'util/time.c',
)

umbrielfx_deps = [
  libdrm_dep,
  pixman_dep,
  umbrielfx_dl_dep,
  umbrielfx_egl_dep,
  umbrielfx_gbm_dep,
  umbrielfx_glesv2_dep,
  umbrielfx_math_dep,
  umbrielfx_rt_dep,
  wayland_server_dep,
  wlroots_dep,
]

# ICC profile evaluation for client-supplied color management. The root
# project's option-gated lcms2 lookup decides this with the compositor's ICC
# path: without lcms2 the fallback rejects ICC profiles and leaves the
# parametric transforms.
if lcms2_dep.found()
  umbrielfx_deps += lcms2_dep
  umbrielfx_sources += files('render/color_lcms2.c')
else
  umbrielfx_sources += files('render/color_fallback.c')
endif

# wlroots' layer-shell header pulls in the generated server protocol header.
umbrielfx_sources += layer_shell_protocol_h

umbrielfx_little_endian = target_machine.endian() == 'little'

umbrielfx_c_args = [
  '-D_POSIX_C_SOURCE=200809L',
  '-DWLR_USE_UNSTABLE',
  '-DWLR_PRIVATE=',
  '-DWLR_LITTLE_ENDIAN=@0@'.format(umbrielfx_little_endian.to_int()),
  '-DWLR_BIG_ENDIAN=@0@'.format((not umbrielfx_little_endian).to_int()),
]

# Keep wlr_log's __FILE__ output relative to the source root rather than
# leaking the absolute build path.
umbrielfx_relative_dir = fs.relative_to(
  meson.current_source_dir(),
  meson.global_build_root(),
) + '/'
if cc.has_argument('-fmacro-prefix-map=/prefix/to/hide=')
  umbrielfx_c_args += '-fmacro-prefix-map=@0@='.format(umbrielfx_relative_dir)
else
  umbrielfx_c_args += '-D_WLR_REL_SRC_DIR="@0@"'.format(umbrielfx_relative_dir)
endif

umbrielfx_c_args += cc.get_supported_arguments([
  '-Wundef',
  '-Wlogical-op',
  '-Wmissing-include-dirs',
  '-Wold-style-definition',
  '-Wpointer-arith',
  '-Winit-self',
  '-Wstrict-prototypes',
  '-Wimplicit-fallthrough=2',
  '-Wendif-labels',
  '-Wstrict-aliasing=2',
  '-Woverflow',
  '-Wmissing-prototypes',
  '-Walloca',

  '-Wno-missing-braces',
  '-Wno-missing-field-initializers',
  '-Wno-unused-parameter',
])

# Without these, tracy.c and every TRACY_* call site compile away.
if tracy_dep.found()
  umbrielfx_deps += tracy_dep
  umbrielfx_c_args += ['-DTRACY_ENABLE', '-DTRACY_ON_DEMAND']
endif

# Shaders are compiled at runtime, so they ship as generated char arrays rather
# than data files an installed binary would have to locate.
umbrielfx_shader_embed = find_program(
  'render/fx_renderer/shaders/embed.sh',
  native: true,
)
foreach shader : [
  'blur1.frag',
  'blur2.frag',
  'border.frag',
  'box_shadow.frag',
  'box_shadow.glsl',
  'common.vert',
  'corner_alpha.frag',
  'corner_shape.glsl',
  'effect_light.frag',
  'icc_lut.frag',
  'output.frag',
  'quad.frag',
  'quad_round.frag',
  'tex.frag',
]
  umbrielfx_sources += custom_target(
    shader.underscorify() + '_src.h',
    command: [umbrielfx_shader_embed, shader.underscorify() + '_src'],
    input: 'render/fx_renderer/shaders' / shader,
    output: shader.underscorify() + '_src.h',
    feed: true,
    capture: true,
  )
endforeach

# Only `include` reaches the compositor. `internal` holds headers whose paths
# (`render/`, `types/`, `util/`) would otherwise sit at the root of every
# compositor translation unit's include path.
umbrielfx_inc = include_directories('include')
umbrielfx_internal_inc = include_directories('internal')

umbrielfx_lib = static_library(
  'umbrielfx',
  umbrielfx_sources,
  c_args: umbrielfx_c_args,
  dependencies: umbrielfx_deps,
  include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
  override_options: [
    'c_std=' + (meson.version().version_compare('>=1.4.0') ? 'c23,c11' : 'c11'),
  ],
  install: false,
)

# link_whole: the scene graph registers node type handlers and format tables
# through constructors and tables the compositor never names directly, so
# archive member pruning would drop them.
umbrielfx_dep = declare_dependency(
  link_whole: umbrielfx_lib,
  dependencies: umbrielfx_deps,
  include_directories: umbrielfx_inc,
)

if build_tests
  umbrielfx_hdr_capture_test = executable(
    'umbrielfx-hdr-capture-test',
    'tests/hdr_capture.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )
  test('hdr-sdr-capture', umbrielfx_hdr_capture_test, suite: 'umbrielfx')

  umbrielfx_color_test = executable(
    'umbrielfx-color-test',
    'tests/color.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )
  foreach case_name : [
    'blur-region-alignment',
    'blur-region-coverage',
    'shadow-fractional-alignment',
    'implicit-srgb-target',
    'scene-unset-primaries',
    'scene-custom-color',
    'scene-custom-white',
    'scene-custom-bt1886',
    'scene-scrgb-absolute-luminance',
    'scene-hdr-sdr-fallback',
    'hdr-white-point-math',
    'compose-lut-fold',
    'hdr-white-point',
    'sdr-white-point-alpha',
    'sdr-curve-consistency',
    'sdr-transfer-policy',
    'optimized-blur-sdr-curve',
    'optimized-blur-encoded-cache',
    'optimized-blur-size-change',
    'optimized-blur-copy-failure',
    'blur-source-failure',
    'gamma22-to-srgb',
    'pq-roundtrip',
    'bt2020-to-srgb',
    'scrgb-negative-channels',
    'fp16-blending',
    'fp16-blur',
    'fp16-blur-effects',
    'fp16-save-restore',
    'save-restore-region-edge',
    'sdr10-blur-buffer-format',
    'optimized-blur-format-cache',
    'shared-output-buffers',
    'output-lut-cache',
    'shared-sdr-capture',
    'shared-output-transform-transition',
    'shared-sdr-capture-lock',
    'shared-sdr-capture-storage-change',
    'capture-read-format',
    'framebuffer-texture-binding',
    'external-texture-sampler-units',
    'sdr-composition-selection',
    'sdr-composition-10bit-selection',
    'sdr-composition-alpha-copy',
  ]
    test(
      'color-' + case_name,
      umbrielfx_color_test,
      args: case_name,
      # radeonsi's color compression intermittently drops small pixel blocks from this case's reference frame on RDNA3.
      env: case_name == 'blur-region-coverage' ? ['AMD_DEBUG=nodcc'] : [],
      suite: 'umbrielfx',
    )
  endforeach

  umbrielfx_readback_test = executable(
    'umbrielfx-readback-test',
    'tests/readback.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )
  foreach case_name : ['linear-target', 'linear-xrgb-target', 'linear-shm-capture', 'full-format-avoids-readback']
    test('readback-' + case_name, umbrielfx_readback_test, args: case_name, suite: 'umbrielfx')
  endforeach

  umbrielfx_render_timer_test = executable(
    'umbrielfx-render-timer-test',
    'tests/render_timer.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )
  test('render-timer-duration-after-finish', umbrielfx_render_timer_test, suite: 'umbrielfx')

  umbrielfx_capture_pacing_test = executable(
    'umbrielfx-capture-pacing-test',
    'tests/capture_pacing.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )

  test(
    'capture-pacing',
    umbrielfx_capture_pacing_test,
    suite: 'umbrielfx',
  )

  shell_composite_test = executable(
    'umbrielfx-shell-composite-test', 'tests/shell_composite.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )
  test('shell-composite', shell_composite_test, suite: 'umbrielfx')

  umbrielfx_effects_test = executable(
    'umbrielfx-effects-test',
    'tests/effects.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )
  foreach case_name : [
    'capture-scheduling',
    'repeat-frame',
    'repeat-frame-scratch',
    'kinds',
    'reads',
    'uniforms',
    'long-running-trig',
    'expand',
    'renderer-destroy',
    'persistent-scene',
    'direct-scanout-occluded',
    'occlusion',
    'background-clear',
    'fractional-geometry',
    'fractional-snapshot',
    'fractional-occlusion',
    'fractional-viewport',
    'continuous-sampling',
    'composite-window-slide',
    'continuous-border',
    'damage-confinement',
    'whole-box-invalidation',
    'kept-border-effect',
    'cast-shadow-edge',
    'transient-policy',
    'margin-damage',
    'move-margin-damage',
    'offscreen-margin',
    'effect-bounds',
    'border-color-damage',
    'blur-covered-bottom',
    'border-geometry',
    'blur-bounds',
    'blur-mask-damage',
    'blur-mask-opaque-cover',
    'live-blur-cache',
    'border-geometry-tree',
    'border-light',
    'border-light-capture',
    'border-light-hdr-low-alpha',
    'border-light-lifecycle',
    'border-light-motion',
    'visible-in-box',
    'in-place',
    'damage-expansion',
    'cast-shadow-damage',
    'capture-policy',
    'capture-policy-encoding',
    'capture-feedback',
    'freeze-history',
    'workspace-reveal',
    'in-place-feedback',
    'capture-composition',
    'capture-exclusion',
    'in-place-shape',
    'corner-shape',
    'rounded-texture',
    'output-effects',
    'audio-spectrum',
  ]
    test(
      'effects-' + case_name,
      umbrielfx_effects_test,
      args: case_name,
      # radeonsi's color compression drops small pixel blocks from this case's partial repaints on RDNA3.
      env: case_name == 'live-blur-cache' ? ['AMD_DEBUG=nodcc'] : [],
      suite: 'umbrielfx',
    )
  endforeach

  umbrielfx_perf_budget_test = executable(
    'umbrielfx-perf-budget-test',
    'tests/perf_budget.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
    build_by_default: false,
  )
  foreach case_name : [
    'scratch-pool-eviction',
    'scratch-large-working-set',
    'scratch-alternating-users',
    'live-blur-level-budget',
    'persistent-cache-eviction',
    'update-batch',
  ]
    test('perf-budget-' + case_name, umbrielfx_perf_budget_test, args: case_name, suite: 'umbrielfx')
  endforeach

  # Renderer ownership and descriptor stability against a real GPU. It takes
  # DRM render nodes as arguments, so it is a tool run by `just gpu-test`
  # rather than a suite entry. Built by default so the warning gate compiles
  # it.
  executable(
    'umbrielfx-renderer-test',
    'tests/renderer.c',
    c_args: umbrielfx_c_args,
    dependencies: umbrielfx_deps,
    include_directories: [umbrielfx_inc, umbrielfx_internal_inc],
    link_with: umbrielfx_lib,
  )

  if cc.get_define('WLR_HAS_GLES2_RENDERER', prefix: '#include <wlr/config.h>', dependencies: wlroots_dep) == '1'
    umbrielfx_egl_abi_test = executable(
      'umbrielfx-egl-abi-test',
      'tests/egl_abi.c',
      c_args: umbrielfx_c_args,
      dependencies: umbrielfx_deps,
      include_directories: umbrielfx_internal_inc,
      export_dynamic: true,
      build_by_default: false,
    )
    test('umbrielfx-egl-abi', umbrielfx_egl_abi_test, suite: 'umbrielfx')
  endif
  # umbrielfx's scene structs must extend wlroots' as a strict prefix. One source,
  # built against each header, proves the offsets still agree.
  umbrielfx_abi_probes = []
  foreach probe : [
    ['wlroots', '<wlr/types/wlr_scene.h>', [wlroots_dep]],
    ['umbrielfx', '<umbrielfx/types/wlr_scene.h>', [wlroots_dep, umbrielfx_dep]],
  ]
    umbrielfx_abi_probes += executable(
      'umbrielfx-abi-probe-' + probe[0],
      'tests/abi.c',
      c_args: umbrielfx_c_args + ['-DABI_PROBE_HEADER=' + probe[1]],
      dependencies: probe[2],
      build_by_default: false,
    )
  endforeach

  test(
    'scene-abi',
    find_program('tests/abi_compare.sh', native: true),
    args: umbrielfx_abi_probes,
    suite: 'umbrielfx',
  )
endif
