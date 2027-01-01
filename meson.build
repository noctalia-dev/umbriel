project(
  'umbriel',
  ['c', 'cpp'],
  version: files('VERSION'),
  meson_version: '>=1.3',
  default_options: [
    'cpp_std=c++23',
    'warning_level=2',
    'werror=false',
    'b_ndebug=if-release',
  ],
)

# wl_container_of recovers listener owners with offsetof on non-standard-layout classes, which
# GCC and clang support; silence the conditionally-supported warning at every expansion site.
add_project_arguments(
  '-DWLR_USE_UNSTABLE',
  '-Wno-invalid-offsetof',
  language: 'cpp',
)
git_program = find_program('git', required: false)
if git_program.found()
  umbriel_git_revision_h = vcs_tag(
    input: 'src/core/git_revision.h.in',
    output: 'umbriel_git_revision.h',
    command: [git_program, 'describe', '--tags', '--always', '--dirty=-dirty', '--abbrev=12'],
    fallback: 'unknown',
  )
else
  umbriel_git_revision_config = configuration_data()
  umbriel_git_revision_config.set('VCS_TAG', 'unknown')
  umbriel_git_revision_h = configure_file(
    input: 'src/core/git_revision.h.in',
    output: 'umbriel_git_revision.h',
    configuration: umbriel_git_revision_config,
  )
endif

umbriel_data_dir = get_option('prefix') / get_option('datadir')
umbriel_data_dir_config = configuration_data()
umbriel_data_dir_config.set_quoted('UMBRIEL_DATA_DIR', umbriel_data_dir)
configure_file(
  input: 'src/config/data_dir.h.in',
  output: 'umbriel_data_dir.h',
  configuration: umbriel_data_dir_config,
)
init_system = get_option('init')
systemd_session_services = init_system in ['all', 'systemd']
dinit_session_services = init_system in ['all', 'dinit']
session_services_config = configuration_data()
session_services_config.set10('UMBRIEL_SYSTEMD_SESSION_SERVICES', systemd_session_services)
configure_file(output: 'umbriel_session_services.h', configuration: session_services_config)
add_project_arguments(
  '-DWLR_USE_UNSTABLE',
  language: 'c',
)

# Version floors here are the union of the compositor's needs and umbrielfx's.
wayland_server_dep = dependency('wayland-server', version: '>=1.24')
wayland_client_dep = dependency('wayland-client')
wayland_protocols_dep = dependency('wayland-protocols', version: '>=1.47')
# umbrielfx compiles against wlroots' private struct layouts, so it is pinned to
# one minor series rather than tracking whatever is installed. The floor is
# 0.20.1: its scene surface code reads `wlr_surface_output.suspended`.
wlroots_dep = dependency('wlroots-0.20', version: ['>=0.20.1', '<0.21.0'])
cpp = meson.get_compiler('cpp')
fs = import('fs')

# Unit tests, harness clients, and umbrielfx's checks are defined only when
# `tests` resolves to enabled. Auto mode covers unsanitized debug builds, so a
# distribution release build defines no test targets and `meson install` never
# builds one.
tests_opt = get_option('tests')
build_tests = tests_opt.enabled() or (
  tests_opt.auto()
  and get_option('buildtype') == 'debug'
  and get_option('b_sanitize') == 'none'
)

# Harness-only behavior is compiled out of anything but a debug build unless requested, so a release cannot expose it.
harness_opt = get_option('harness')
build_harness = harness_opt.enabled() or (harness_opt.auto() and get_option('buildtype') == 'debug')
if build_harness
  add_project_arguments('-DUMBRIEL_HARNESS', language: 'cpp')
endif

if cpp.get_define('WLR_HAS_SESSION', prefix: '#include <wlr/config.h>', dependencies: wlroots_dep) != '1'
  error('Umbriel requires wlroots built with session support')
endif
wlr_has_drm_backend = cpp.get_define(
  'WLR_HAS_DRM_BACKEND',
  prefix: '#include <wlr/config.h>',
  dependencies: wlroots_dep,
) == '1'
add_project_arguments(
  '-DUMBRIEL_HAS_DRM_BACKEND=' + wlr_has_drm_backend.to_int().to_string(),
  language: 'cpp',
)
if cpp.get_define('WLR_HAS_LIBINPUT_BACKEND', prefix: '#include <wlr/config.h>', dependencies: wlroots_dep) != '1'
  error('Umbriel requires wlroots built with the libinput backend')
endif
# X11 application support needs both an Xwayland-capable wlroots and every xcb library.
xwayland_opt = get_option('xwayland')
build_xwayland = false
xcb_deps = []
if not xwayland_opt.disabled()
  build_xwayland = cpp.get_define(
    'WLR_HAS_XWAYLAND',
    prefix: '#include <wlr/config.h>',
    dependencies: wlroots_dep,
  ) == '1'
  if xwayland_opt.enabled() and not build_xwayland
    error('Umbriel requires wlroots built with Xwayland support; pass -Dxwayland=disabled to build without it')
  endif
endif
if build_xwayland
  xcb_dep = dependency('xcb', required: xwayland_opt)
  xcb_icccm_dep = dependency('xcb-icccm', required: xwayland_opt)
  xcb_ewmh_dep = dependency('xcb-ewmh', required: xwayland_opt)
  xcb_shape_dep = dependency('xcb-shape', required: xwayland_opt)
  xcb_randr_dep = dependency('xcb-randr', required: xwayland_opt)
  xcb_deps = [xcb_dep, xcb_icccm_dep, xcb_ewmh_dep, xcb_shape_dep, xcb_randr_dep]
  foreach dep : xcb_deps
    build_xwayland = build_xwayland and dep.found()
  endforeach
endif
add_project_arguments(
  '-DUMBRIEL_HAS_XWAYLAND=' + build_xwayland.to_int().to_string(),
  language: ['c', 'cpp'],
)
summary('Xwayland', build_xwayland, bool_yn: true)

# jemalloc keeps a long-running compositor's heap compact: fewer arenas and fast page decay bound RSS. It interposes malloc only on glibc, so other libc builds
# skip it (auto) or fail (enabled).
jemalloc_option = get_option('jemalloc')
is_glibc = cpp.get_define('__GLIBC__', prefix: '#include <features.h>') != ''
jemalloc_deps = []
jemalloc_cpp_args = []

if jemalloc_option.enabled() and not is_glibc
  error('jemalloc support requires glibc')
endif

if is_glibc
  jemalloc_dep = dependency('jemalloc', required: jemalloc_option)
  if jemalloc_dep.found()
    jemalloc_deps += [jemalloc_dep]
    jemalloc_cpp_args += ['-DUMBRIEL_USE_JEMALLOC=1']
  endif
endif

xkbcommon_dep = dependency('xkbcommon', version: '>=1.10.0')
libinput_dep = dependency('libinput', version: '>=1.29')
libeis_dep = dependency('libeis-1.0', version: '>=1.3')
pixman_dep = dependency('pixman-1', version: '>=0.43.0')
tomlplusplus_dep = dependency('tomlplusplus')
nlohmann_json_dep = dependency('nlohmann_json')
cairo_dep = dependency('cairo')
png_dep = dependency('libpng')
pangocairo_dep = dependency('pangocairo')
libdrm_dep = dependency('libdrm', version: '>=2.4.129')
libdisplay_info_dep = dependency('libdisplay-info', version: '>=0.3.0')
libudev_dep = dependency('libudev', required: false)
# Optional ICC support: this single lookup feeds both the output characterization
# and umbrielfx's client-ICC evaluation, so -Dlcms2=disabled builds an lcms2-free
# tree in which both compile their inert fallbacks.
lcms2_dep = dependency('lcms2', required: get_option('lcms2'))
add_project_arguments(
  '-DUMBRIEL_HAS_LCMS2=' + lcms2_dep.found().to_int().to_string(),
  language: ['c', 'cpp'],
)
native_drm_policy_supported = wlr_has_drm_backend and libudev_dep.found()
native_drm_policy_deps = []
if native_drm_policy_supported
  native_drm_policy_deps += libudev_dep
endif
add_project_arguments(
  '-DUMBRIEL_HAS_NATIVE_DRM_POLICY=' + native_drm_policy_supported.to_int().to_string(),
  language: 'cpp',
)

wayland_scanner = find_program('wayland-scanner')

input_capture_server_h = custom_target(
  'umbriel-input-capture-v1-server-protocol.h',
  input: 'protocols/umbriel-input-capture-v1.xml',
  output: 'umbriel-input-capture-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
input_capture_client_h = custom_target(
  'umbriel-input-capture-v1-client-protocol.h',
  input: 'protocols/umbriel-input-capture-v1.xml',
  output: 'umbriel-input-capture-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
input_capture_protocol_c = custom_target(
  'umbriel-input-capture-v1-protocol.c',
  input: 'protocols/umbriel-input-capture-v1.xml',
  output: 'umbriel-input-capture-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

global_shortcuts_server_h = custom_target(
  'umbriel-global-shortcuts-v1-server-protocol.h',
  input: 'protocols/umbriel-global-shortcuts-v1.xml',
  output: 'umbriel-global-shortcuts-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
global_shortcuts_client_h = custom_target(
  'umbriel-global-shortcuts-v1-client-protocol.h',
  input: 'protocols/umbriel-global-shortcuts-v1.xml',
  output: 'umbriel-global-shortcuts-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
global_shortcuts_protocol_c = custom_target(
  'umbriel-global-shortcuts-v1-protocol.c',
  input: 'protocols/umbriel-global-shortcuts-v1.xml',
  output: 'umbriel-global-shortcuts-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

screen_capture_client_h = custom_target(
  'umbriel-screen-capture-v1-client-protocol.h',
  input: 'protocols/umbriel-screen-capture-v1.xml',
  output: 'umbriel-screen-capture-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
screen_capture_server_h = custom_target(
  'umbriel-screen-capture-v1-server-protocol.h',
  input: 'protocols/umbriel-screen-capture-v1.xml',
  output: 'umbriel-screen-capture-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
screen_capture_protocol_c = custom_target(
  'umbriel-screen-capture-v1-protocol.c',
  input: 'protocols/umbriel-screen-capture-v1.xml',
  output: 'umbriel-screen-capture-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

capture_scale_server_h = custom_target(
  'umbriel-capture-scale-v1-server-protocol.h',
  input: 'protocols/umbriel-capture-scale-v1.xml',
  output: 'umbriel-capture-scale-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
capture_scale_client_h = custom_target(
  'umbriel-capture-scale-v1-client-protocol.h',
  input: 'protocols/umbriel-capture-scale-v1.xml',
  output: 'umbriel-capture-scale-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
capture_scale_protocol_c = custom_target(
  'umbriel-capture-scale-v1-protocol.c',
  input: 'protocols/umbriel-capture-scale-v1.xml',
  output: 'umbriel-capture-scale-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

output_region_capture_server_h = custom_target(
  'umbriel-output-region-capture-v1-server-protocol.h',
  input: 'protocols/umbriel-output-region-capture-v1.xml',
  output: 'umbriel-output-region-capture-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
output_region_capture_client_h = custom_target(
  'umbriel-output-region-capture-v1-client-protocol.h',
  input: 'protocols/umbriel-output-region-capture-v1.xml',
  output: 'umbriel-output-region-capture-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
output_region_capture_protocol_c = custom_target(
  'umbriel-output-region-capture-v1-protocol.c',
  input: 'protocols/umbriel-output-region-capture-v1.xml',
  output: 'umbriel-output-region-capture-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

toplevel_icon_server_h = custom_target(
  'umbriel-toplevel-icon-v1-server-protocol.h',
  input: 'protocols/umbriel-toplevel-icon-v1.xml',
  output: 'umbriel-toplevel-icon-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_icon_client_h = custom_target(
  'umbriel-toplevel-icon-v1-client-protocol.h',
  input: 'protocols/umbriel-toplevel-icon-v1.xml',
  output: 'umbriel-toplevel-icon-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_icon_protocol_c = custom_target(
  'umbriel-toplevel-icon-v1-protocol.c',
  input: 'protocols/umbriel-toplevel-icon-v1.xml',
  output: 'umbriel-toplevel-icon-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

# umbrielfx's vendored layer-shell scene helper needs this server header, so it
# is generated before the subdir that consumes it.
layer_shell_protocol_h = custom_target(
  'wlr-layer-shell-unstable-v1-protocol.h',
  input: 'protocols/wlr-layer-shell-unstable-v1.xml',
  output: 'wlr-layer-shell-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)

# wlroots' layer-shell header includes the generated header by name, so any
# target reaching src/wlr.h needs it generated and on its include path. It lands
# in the build root, which only root-scope targets get for free.
layer_shell_protocol_dep = declare_dependency(
  sources: layer_shell_protocol_h,
  include_directories: include_directories('.'),
)

# Off by default: an enabled client opens a listening socket. The probe is
# `___tracy_connected` because the no-op stub still links and records nothing.
tracy_dep = dependency('tracy', required: get_option('tracy'))
if tracy_dep.found()
  if not cpp.has_function(
    '___tracy_connected',
    args: ['-DTRACY_ENABLE', '-DTRACY_ON_DEMAND'],
    prefix: '#include <tracy/TracyC.h>',
    dependencies: tracy_dep,
  )
    error('the Tracy client must be built with TRACY_ENABLE=ON and TRACY_ON_DEMAND=ON')
  endif
  # C++ needs the same definitions so both sets of zones share one timeline.
  add_project_arguments('-DTRACY_ENABLE', '-DTRACY_ON_DEMAND', language: 'cpp')
endif

# Umbriel's fork of the wlroots scene graph and renderer. No installed package
# can supply it, so it is never probed for.
subdir('umbrielfx')

# wlroots cursor-shape header pulls enum defs from wayland-protocols.
wayland_protocols_enums = declare_dependency(
  include_directories: include_directories(
    wayland_protocols_dep.get_variable(pkgconfig: 'includedir'),
    is_system: true,
  ),
)

layer_shell_client_h = custom_target(
  'wlr-layer-shell-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-layer-shell-unstable-v1.xml',
  output: 'wlr-layer-shell-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
layer_shell_client_c = custom_target(
  'wlr-layer-shell-unstable-v1-client-protocol.c',
  input: 'protocols/wlr-layer-shell-unstable-v1.xml',
  output: 'wlr-layer-shell-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

wlr_data_control_client_h = custom_target(
  'wlr-data-control-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-data-control-unstable-v1.xml',
  output: 'wlr-data-control-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
wlr_data_control_client_c = custom_target(
  'wlr-data-control-unstable-v1-client-protocol.c',
  input: 'protocols/wlr-data-control-unstable-v1.xml',
  output: 'wlr-data-control-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_data_control_client_h = custom_target(
  'ext-data-control-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-data-control/ext-data-control-v1.xml',
  output: 'ext-data-control-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_data_control_client_c = custom_target(
  'ext-data-control-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-data-control/ext-data-control-v1.xml',
  output: 'ext-data-control-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

foreign_toplevel_client_h = custom_target(
  'wlr-foreign-toplevel-management-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-foreign-toplevel-management-unstable-v1.xml',
  output: 'wlr-foreign-toplevel-management-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
foreign_toplevel_client_c = custom_target(
  'wlr-foreign-toplevel-management-unstable-v1-client-protocol.c',
  input: 'protocols/wlr-foreign-toplevel-management-unstable-v1.xml',
  output: 'wlr-foreign-toplevel-management-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_shell_client_h = custom_target(
  'xdg-shell-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml',
  output: 'xdg-shell-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_shell_client_c = custom_target(
  'xdg-shell-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml',
  output: 'xdg-shell-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

toplevel_drag_xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-drag/xdg-toplevel-drag-v1.xml'
toplevel_drag_server_h = custom_target(
  'xdg-toplevel-drag-v1-server-protocol.h',
  input: toplevel_drag_xml,
  output: 'xdg-toplevel-drag-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_drag_client_h = custom_target(
  'xdg-toplevel-drag-v1-client-protocol.h',
  input: toplevel_drag_xml,
  output: 'xdg-toplevel-drag-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_drag_c = custom_target(
  'xdg-toplevel-drag-v1-protocol.c',
  input: toplevel_drag_xml,
  output: 'xdg-toplevel-drag-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

pointer_gestures_server_h = custom_target(
  'pointer-gestures-unstable-v1-server-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/pointer-gestures/pointer-gestures-unstable-v1.xml',
  output: 'pointer-gestures-unstable-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)

pointer_warp_xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/pointer-warp/pointer-warp-v1.xml'
pointer_warp_server_h = custom_target(
  'pointer-warp-v1-server-protocol.h',
  input: pointer_warp_xml,
  output: 'pointer-warp-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
pointer_warp_client_h = custom_target(
  'pointer-warp-v1-client-protocol.h',
  input: pointer_warp_xml,
  output: 'pointer-warp-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
pointer_warp_protocol_c = custom_target(
  'pointer-warp-v1-protocol.c',
  input: pointer_warp_xml,
  output: 'pointer-warp-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

text_input_client_h = custom_target(
  'text-input-unstable-v3-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/text-input/text-input-unstable-v3.xml',
  output: 'text-input-unstable-v3-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
text_input_client_c = custom_target(
  'text-input-unstable-v3-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/text-input/text-input-unstable-v3.xml',
  output: 'text-input-unstable-v3-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

legacy_decoration_client_h = custom_target(
  'server-decoration-client-protocol.h',
  input: 'protocols/server-decoration.xml',
  output: 'server-decoration-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
legacy_decoration_client_c = custom_target(
  'server-decoration-client-protocol.c',
  input: 'protocols/server-decoration.xml',
  output: 'server-decoration-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_decoration_client_h = custom_target(
  'xdg-decoration-unstable-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  output: 'xdg-decoration-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_decoration_client_c = custom_target(
  'xdg-decoration-unstable-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  output: 'xdg-decoration-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_activation_client_h = custom_target(
  'xdg-activation-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-activation/xdg-activation-v1.xml',
  output: 'xdg-activation-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_activation_client_c = custom_target(
  'xdg-activation-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-activation/xdg-activation-v1.xml',
  output: 'xdg-activation-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_toplevel_tag_client_h = custom_target(
  'xdg-toplevel-tag-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-tag/xdg-toplevel-tag-v1.xml',
  output: 'xdg-toplevel-tag-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_toplevel_tag_client_c = custom_target(
  'xdg-toplevel-tag-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-tag/xdg-toplevel-tag-v1.xml',
  output: 'xdg-toplevel-tag-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_toplevel_icon_client_h = custom_target(
  'xdg-toplevel-icon-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-icon/xdg-toplevel-icon-v1.xml',
  output: 'xdg-toplevel-icon-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_toplevel_icon_client_c = custom_target(
  'xdg-toplevel-icon-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-icon/xdg-toplevel-icon-v1.xml',
  output: 'xdg-toplevel-icon-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_dialog_client_h = custom_target(
  'xdg-dialog-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-dialog/xdg-dialog-v1.xml',
  output: 'xdg-dialog-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_dialog_client_c = custom_target(
  'xdg-dialog-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-dialog/xdg-dialog-v1.xml',
  output: 'xdg-dialog-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_foreign_client_h = custom_target(
  'xdg-foreign-unstable-v2-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml',
  output: 'xdg-foreign-unstable-v2-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_foreign_client_c = custom_target(
  'xdg-foreign-unstable-v2-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml',
  output: 'xdg-foreign-unstable-v2-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

content_type_client_h = custom_target(
  'content-type-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/content-type/content-type-v1.xml',
  output: 'content-type-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
content_type_client_c = custom_target(
  'content-type-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/content-type/content-type-v1.xml',
  output: 'content-type-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

color_management_client_h = custom_target(
  'color-management-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
color_management_client_c = custom_target(
  'color-management-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

tearing_control_client_h = custom_target(
  'tearing-control-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/tearing-control/tearing-control-v1.xml',
  output: 'tearing-control-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
tearing_control_client_c = custom_target(
  'tearing-control-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/tearing-control/tearing-control-v1.xml',
  output: 'tearing-control-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

color_management_server_h = custom_target(
  'color-management-v1-server-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
color_management_server_c = custom_target(
  'color-management-v1-server-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-server-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
ext_background_effect_xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-background-effect/ext-background-effect-v1.xml'
overview_search_xml = files('protocols/umbriel-overview-search-v1.xml')
overview_search_server_h = custom_target(
  'umbriel-overview-search-v1-server-protocol.h',
  input: overview_search_xml,
  output: 'umbriel-overview-search-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
overview_search_server_c = custom_target(
  'umbriel-overview-search-v1-server-protocol.c',
  input: overview_search_xml,
  output: 'umbriel-overview-search-v1-server-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
shell_material_xml = files('protocols/umbriel-shell-material-v1.xml')
shell_material_server_h = custom_target(
  'umbriel-shell-material-v1-server-protocol.h',
  input: shell_material_xml,
  output: 'umbriel-shell-material-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
shell_material_client_h = custom_target(
  'umbriel-shell-material-v1-client-protocol.h',
  input: shell_material_xml,
  output: 'umbriel-shell-material-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
shell_material_server_c = custom_target(
  'umbriel-shell-material-v1-server-protocol.c',
  input: shell_material_xml,
  output: 'umbriel-shell-material-v1-server-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
ext_background_effect_server_h = custom_target(
  'ext-background-effect-v1-server-protocol.h',
  input: ext_background_effect_xml,
  output: 'ext-background-effect-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
ext_background_effect_server_c = custom_target(
  'ext-background-effect-v1-server-protocol.c',
  input: ext_background_effect_xml,
  output: 'ext-background-effect-v1-server-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
ext_background_effect_client_h = custom_target(
  'ext-background-effect-v1-client-protocol.h',
  input: ext_background_effect_xml,
  output: 'ext-background-effect-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_background_effect_client_c = custom_target(
  'ext-background-effect-v1-client-protocol.c',
  input: ext_background_effect_xml,
  output: 'ext-background-effect-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_output_server_h = custom_target(
  'xdg-output-unstable-v1-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
  output: 'xdg-output-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
xdg_output_server_c = custom_target(
  'xdg-output-unstable-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
  output: 'xdg-output-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

viewporter_client_h = custom_target(
  'viewporter-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/viewporter/viewporter.xml',
  output: 'viewporter-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
viewporter_client_c = custom_target(
  'viewporter-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/viewporter/viewporter.xml',
  output: 'viewporter-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

fractional_scale_client_h = custom_target(
  'fractional-scale-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/fractional-scale/fractional-scale-v1.xml',
  output: 'fractional-scale-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
fractional_scale_client_c = custom_target(
  'fractional-scale-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/fractional-scale/fractional-scale-v1.xml',
  output: 'fractional-scale-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

linux_dmabuf_client_h = custom_target(
  'linux-dmabuf-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  output: 'linux-dmabuf-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
linux_dmabuf_client_c = custom_target(
  'linux-dmabuf-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  output: 'linux-dmabuf-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

linux_drm_syncobj_client_h = custom_target(
  'linux-drm-syncobj-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml',
  output: 'linux-drm-syncobj-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
linux_drm_syncobj_client_c = custom_target(
  'linux-drm-syncobj-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml',
  output: 'linux-drm-syncobj-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_image_capture_source_client_h = custom_target(
  'ext-image-capture-source-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
  output: 'ext-image-capture-source-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

ext_image_capture_source_client_c = custom_target(
  'ext-image-capture-source-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
  output: 'ext-image-capture-source-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_image_copy_capture_client_h = custom_target(
  'ext-image-copy-capture-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
  output: 'ext-image-copy-capture-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

ext_image_copy_capture_client_c = custom_target(
  'ext-image-copy-capture-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
  output: 'ext-image-copy-capture-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_foreign_toplevel_list_client_h = custom_target(
  'ext-foreign-toplevel-list-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
  output: 'ext-foreign-toplevel-list-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_foreign_toplevel_list_protocol_c = custom_target(
  'ext-foreign-toplevel-list-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
  output: 'ext-foreign-toplevel-list-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

idle_inhibit_client_h = custom_target(
  'idle-inhibit-unstable-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
  output: 'idle-inhibit-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
idle_inhibit_client_c = custom_target(
  'idle-inhibit-unstable-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
  output: 'idle-inhibit-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
constraint_client_protocols = []
foreach protocol : ['pointer-constraints', 'relative-pointer', 'pointer-gestures']
  protocol_xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable' / protocol / (protocol + '-unstable-v1.xml')
  constraint_client_protocols += custom_target(
    protocol + '-unstable-v1-client-protocol.h',
    input: protocol_xml,
    output: protocol + '-unstable-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  constraint_client_protocols += custom_target(
    protocol + '-unstable-v1-protocol.c',
    input: protocol_xml,
    output: protocol + '-unstable-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

keyboard_shortcuts_inhibit_client_h = custom_target(
  'keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml',
  output: 'keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
keyboard_shortcuts_inhibit_client_c = custom_target(
  'keyboard-shortcuts-inhibit-unstable-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml',
  output: 'keyboard-shortcuts-inhibit-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
ext_idle_notify_client_h = custom_target(
  'ext-idle-notify-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-idle-notify/ext-idle-notify-v1.xml',
  output: 'ext-idle-notify-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_idle_notify_client_c = custom_target(
  'ext-idle-notify-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-idle-notify/ext-idle-notify-v1.xml',
  output: 'ext-idle-notify-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_session_lock_client_h = custom_target(
  'ext-session-lock-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  output: 'ext-session-lock-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_session_lock_client_c = custom_target(
  'ext-session-lock-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  output: 'ext-session-lock-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

security_context_client_h = custom_target(
  'security-context-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/security-context/security-context-v1.xml',
  output: 'security-context-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
security_context_client_c = custom_target(
  'security-context-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/security-context/security-context-v1.xml',
  output: 'security-context-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

output_mgmt_client_h = custom_target(
  'wlr-output-management-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-output-management-unstable-v1.xml',
  output: 'wlr-output-management-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
output_mgmt_client_c = custom_target(
  'wlr-output-management-unstable-v1-protocol.c',
  input: 'protocols/wlr-output-management-unstable-v1.xml',
  output: 'wlr-output-management-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

virtual_pointer_client_h = custom_target(
  'wlr-virtual-pointer-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-virtual-pointer-unstable-v1.xml',
  output: 'wlr-virtual-pointer-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
virtual_pointer_client_c = custom_target(
  'wlr-virtual-pointer-unstable-v1-protocol.c',
  input: 'protocols/wlr-virtual-pointer-unstable-v1.xml',
  output: 'wlr-virtual-pointer-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

virtual_keyboard_client_h = custom_target(
  'virtual-keyboard-unstable-v1-client-protocol.h',
  input: 'protocols/virtual-keyboard-unstable-v1.xml',
  output: 'virtual-keyboard-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
virtual_keyboard_client_c = custom_target(
  'virtual-keyboard-unstable-v1-protocol.c',
  input: 'protocols/virtual-keyboard-unstable-v1.xml',
  output: 'virtual-keyboard-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

input_method_client_h = custom_target(
  'input-method-unstable-v2-client-protocol.h',
  input: 'protocols/input-method-unstable-v2.xml',
  output: 'input-method-unstable-v2-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
input_method_client_c = custom_target(
  'input-method-unstable-v2-protocol.c',
  input: 'protocols/input-method-unstable-v2.xml',
  output: 'input-method-unstable-v2-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_workspace_client_h = custom_target(
  'ext-workspace-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-workspace/ext-workspace-v1.xml',
  output: 'ext-workspace-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_workspace_client_c = custom_target(
  'ext-workspace-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-workspace/ext-workspace-v1.xml',
  output: 'ext-workspace-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

# Logic with no dependency on the compositor: string parsing and layout geometry. Built once and linked by both the
# compositor and the tests, so a test never recompiles a translation unit. Keep this list free of anything needing
# umbrielfx, pango, or a running server.
pure_sources = files(
  'src/config/change.cpp',
  'src/config/resolve_layout.cpp',
  'src/config/resolve_outputs.cpp',
  'src/config/resolve_rules.cpp',
  'src/config/resolve_workspaces.cpp',
  'src/config/action_args.cpp',
  'src/config/action_parse.cpp',
  'src/config/action_specs.cpp',
  'src/config/chord.cpp',
  'src/config/default_keybinds.cpp',
  'src/config/effect_actions.cpp',
  'src/config/screenshot_options.cpp',
  'src/config/value_parse.cpp',
  'src/core/ipc_commands.cpp',
  'src/config/section.cpp',
  'src/config/effects.cpp',
  'src/input/hot_edge.cpp',
  'src/input/lid_state.cpp',
  'src/input/dwell.cpp',
  'src/input/modifier_tap.cpp',
  'src/core/swipe_tracker.cpp',
  'src/input/keyboard_layout.cpp',
  'src/input/keyboard_leds.cpp',
  'src/input/keyboard_state.cpp',
  'src/input/input_capture_geometry.cpp',
  'src/input/surface_layouts.cpp',
  'src/input/shortcuts_inhibit.cpp',
  'src/input/shortcut_keysym.cpp',
  'src/config/global_shortcut_trigger.cpp',
  'src/input/xcursor_matcher.cpp',
  'src/layout/layout.cpp',
  'src/scene/ssd_frame_geometry.cpp',
  'src/layout/layout_motion.cpp',
  'src/layout/column_stack.cpp',
  'src/layout/strip_geometry.cpp',
  'src/layout/strip_scroll.cpp',
  'src/layout/scrolling.cpp',
  'src/layout/scrolling_resize.cpp',
  'src/layout/scrolling_snapshot.cpp',
  'src/layout/dwindle.cpp',
  'src/layout/master.cpp',
  'src/layout/master_areas.cpp',
  'src/layout/master_geometry.cpp',
  'src/layout/master_resize.cpp',
  'src/layout/stacking.cpp',
  'src/output/direction.cpp',
  'src/core/output_identity.cpp',
  'src/output/greeter_layout.cpp',
  'src/output/enable_overrides.cpp',
  'src/output/format_sequence.cpp',
  'src/output/gamma_transition.cpp',
  'src/output/mode_selection.cpp',
  'src/output/cursor_plane_pace.cpp',
  'src/output/allocator_policy.cpp',
  'src/server/drm_policy.cpp',
  'src/scene/cheatsheet_rows.cpp',
  'src/scene/effect_selection.cpp',
  'src/overview/shortcut_labels.cpp',
  'src/overview/spread_geometry.cpp',
  'src/scene/border_ring.cpp',
  'src/view/effects_rules.cpp',
  'src/view/floating.cpp',
  'src/config/window_region.cpp',
  'src/view/drag_physics.cpp',
  'src/view/popup_constraint.cpp',
)

if build_xwayland
  pure_sources += files(
    'src/xwayland/wm_icon.cpp',
    'src/xwayland/xsettings.cpp',
  )
endif

umbriel_pure_deps = [
  wlroots_dep,
  xkbcommon_dep,
  umbrielfx_dep,
  tomlplusplus_dep,
  layer_shell_protocol_dep,
]

umbriel_pure = static_library(
  'umbriel-pure',
  pure_sources,
  include_directories: include_directories('src'),
  dependencies: umbriel_pure_deps,
)

# What a test needs to use the pure layer: the library, the include root, and
# the dependencies its headers pull in (umbrielfx for the border ring's corner radii).
umbriel_pure_dep = declare_dependency(
  link_with: umbriel_pure,
  include_directories: include_directories('src'),
  dependencies: umbriel_pure_deps,
)

# The compositor itself. main.cpp is deliberately not here: everything lives in a library so a test can link any of it without re-listing or recompiling sources,
# and the executable is just an entry point.
core_sources = files(
  'src/core/animated_color.cpp',
  'src/core/animated_value.cpp',
  'src/core/animation_transition.cpp',
  'src/core/application_scope.cpp',
  'src/core/client_pid.cpp',
  'src/core/curve_parse.cpp',
  'src/core/easing.cpp',
  'src/core/monotonic_easing.cpp',
  'src/core/spring.cpp',
  'src/scene/effect_registry.cpp',
  'src/scene/effect_cadence.cpp',
  'src/scene/output_effects.cpp',
  'src/core/fdlimit.cpp',
  'src/core/log.cpp',
  'src/core/private_state_file.cpp',
  'src/core/scheduling.cpp',
  'src/config/config.cpp',
  'src/config/fields.cpp',
  'src/config/fields_animation.cpp',
  'src/config/fields_drm.cpp',
  'src/config/fields_effects.cpp',
  'src/config/fields_general.cpp',
  'src/config/fields_input.cpp',
  'src/config/fields_keybinds.cpp',
  'src/config/global_shortcuts.cpp',
  'src/config/fields_layout.cpp',
  'src/config/fields_output.cpp',
  'src/config/fields_rules.cpp',
  'src/config/action_request.cpp',
  'src/config/store.cpp',
  'src/config/config_merge.cpp',
  'src/config/overrides.cpp',
  'src/config/config_watcher.cpp',
  'src/config/schema.cpp',
  'src/scene/background_effect.cpp',
  'src/server/backend_manager.cpp',
  'src/server/buffer_protocols.cpp',
  'src/server/drm_lease.cpp',
  'src/output/allocator.cpp',
  'src/output/display_gpu_allocators.cpp',
  'src/output/render_device.cpp',
  'src/server/renderer_recovery.cpp',
  'src/view/activation.cpp',
  'src/server/server.cpp',
  'src/scene/overlays.cpp',
  'src/scene/desktop_chrome.cpp',
  'src/server/permission_prompt.cpp',
  'src/server/permissions.cpp',
  'src/scene/scene_roots.cpp',
  'src/server/config_reload.cpp',
  'src/server/server_events.cpp',
  'src/server/capture_scale_protocol.cpp',
  'src/server/output_region_capture_protocol.cpp',
  'src/view/toplevel_icon_protocol.cpp',
  'src/core/animation_clock.cpp',
  'src/core/seat_focus.cpp',
  'src/focus/focus_manager.cpp',
  'src/focus/hit_test.cpp',
  'src/focus/hover_raise.cpp',
  'src/layer/layer_surfaces.cpp',
  'src/scene/desktop_output.cpp',
  'src/scene/desktop_outputs.cpp',
  'src/server/application_launcher.cpp',
  'src/server/session_runtime.cpp',
  'src/view/capture_sessions.cpp',
  'src/view/client_frames.cpp',
  'src/scene/close_snapshots.cpp',
  'src/server/client_policy.cpp',
  'src/server/lock_controller.cpp',
  'src/server/session_isolation.cpp',
  'src/output/output_topology.cpp',
  'src/output/output_transaction.cpp',
  'src/output/boundary_frames.cpp',
  'src/output/capture_frames.cpp',
  'src/output/configured_state.cpp',
  'src/output/cursor_plane.cpp',
  'src/output/desktop_frame.cpp',
  'src/output/frame_retry.cpp',
  'src/output/layer_arrangement.cpp',
  'src/output/output_color.cpp',
  'src/output/output_content.cpp',
  'src/output/output_recovery.cpp',
  'src/output/output_settings.cpp',
  'src/output/presentation_plot.cpp',
  'src/output/presentation_policy.cpp',
  'src/output/scanout_observer.cpp',
  'src/output/scratch_retirement.cpp',
  'src/server/dmabuf_implicit_barrier.cpp',
  'src/server/syncobj_acquire_barrier.cpp',
  'src/server/syncobj_bufferless_commit.cpp',
  'src/server/syncobj_superseded_release.cpp',
  'src/server/syncobj_unmap_release.cpp',
  'src/server/action_dispatcher.cpp',
  'src/server/actions.cpp',
  'src/server/server_input.cpp',
  'src/server/server_output.cpp',
  'src/server/server_view.cpp',
  'src/server/actions/capture.cpp',
  'src/server/actions/effects.cpp',
  'src/server/actions/focus.cpp',
  'src/server/actions/input.cpp',
  'src/server/actions/layout.cpp',
  'src/server/actions/navigation.cpp',
  'src/server/actions/outputs.cpp',
  'src/server/actions/overview.cpp',
  'src/server/actions/scratchpads.cpp',
  'src/server/actions/session.cpp',
  'src/server/actions/targets.cpp',
  'src/server/actions/windows.cpp',
  'src/server/actions/workspaces.cpp',
  'src/server/clipboard_image.cpp',
  'src/server/screenshot.cpp',
  'src/server/screenshot_capture.cpp',
  'src/server/screenshot_encoder.cpp',
  'src/server/screenshot_job.cpp',
  'src/server/screenshot_protocol.cpp',
  'src/server/screenshot_request.cpp',
  'src/server/screenshot_worker.cpp',
  'src/scene/capture_overlay.cpp',
  'src/scene/color_pick.cpp',
  'src/scene/color_picker_overlay.cpp',
  'src/scene/dmabuf_readback.cpp',
  'src/scene/region_overlay.cpp',
  'src/scene/screenshot_selection.cpp',
  'src/view/effect_selections.cpp',
  'src/output/output.cpp',
  'src/output/session_handoff.cpp',
  'src/output/scanout_surface.cpp',
  'src/output/output_zoom.cpp',
  'src/output/panel_profile.cpp',
  'src/output/hdr_metadata.cpp',
  'src/output/colorimetry.cpp',
  'src/output/color_manager.cpp',
  'src/output/icc_creator.cpp',
  'src/output/image_description.cpp',
  'src/output/parametric_creator.cpp',
  'src/output/protocol_color_description.cpp',
  'src/input/seat.cpp',
  'src/input/bindings.cpp',
  'src/input/capture_approvals.cpp',
  'src/input/capture_devices.cpp',
  'src/input/capture_session.cpp',
  'src/input/client_cursor.cpp',
  'src/input/client_gesture.cpp',
  'src/input/drop_zone_preview.cpp',
  'src/input/dwell_input.cpp',
  'src/input/frame_controls.cpp',
  'src/input/hit_rules.cpp',
  'src/input/hot_zones.cpp',
  'src/input/hover_focus.cpp',
  'src/input/input_activity.cpp',
  'src/input/key_router.cpp',
  'src/input/keyboards.cpp',
  'src/input/pointer_buttons.cpp',
  'src/input/pointer_constraints.cpp',
  'src/input/pointer_devices.cpp',
  'src/input/pointer_focus.cpp',
  'src/input/pointer_grab.cpp',
  'src/input/pointer_hit.cpp',
  'src/input/pointer_warp_protocol.cpp',
  'src/input/shortcuts_inhibitors.cpp',
  'src/input/strip_pan.cpp',
  'src/input/switches.cpp',
  'src/input/tablet_devices.cpp',
  'src/input/tablet_tools.cpp',
  'src/input/tiled_edges.cpp',
  'src/input/touch_devices.cpp',
  'src/input/touch_points.cpp',
  'src/input/wheel_input.cpp',
  'src/input/window_drag.cpp',
  'src/input/window_move.cpp',
  'src/input/window_resize.cpp',
  'src/input/toplevel_drag.cpp',
  'src/input/keyboard.cpp',
  'src/input/system_keymap.cpp',
  'src/input/text_input.cpp',
  'src/input/cursor.cpp',
  'src/input/gestures.cpp',
  'src/input/cursor_image.cpp',
  'src/input/drag_edge_scroll.cpp',
  'src/view/view.cpp',
  'src/view/alone_effects.cpp',
  'src/view/animation_rules.cpp',
  'src/view/capture_protection.cpp',
  'src/view/drag_presentation.cpp',
  'src/view/effect_bindings.cpp',
  'src/view/floating_geometry.cpp',
  'src/view/floating_region.cpp',
  'src/view/floating_size.cpp',
  'src/view/focus_chrome.cpp',
  'src/view/foreign_toplevel.cpp',
  'src/view/fullscreen_state.cpp',
  'src/view/lifecycle_fade.cpp',
  'src/view/maximize_state.cpp',
  'src/view/minimize_state.cpp',
  'src/view/opening_configure.cpp',
  'src/view/opening_placement.cpp',
  'src/view/opening_rules.cpp',
  'src/view/rule_destination.cpp',
  'src/view/rule_effects.cpp',
  'src/view/scene_stacking.cpp',
  'src/view/shell_role.cpp',
  'src/view/surface_content.cpp',
  'src/view/view_blur.cpp',
  'src/view/view_icon.cpp',
  'src/view/view_motion.cpp',
  'src/view/view_opacity.cpp',
  'src/view/window_activation.cpp',
  'src/view/window_placement.cpp',
  'src/view/window_presentation.cpp',
  'src/view/window_rules.cpp',
  'src/view/window_snapshots.cpp',
  'src/view/xdg_role.cpp',
  'src/view/decoration.cpp',
  'src/view/effects.cpp',
  'src/view/presentation.cpp',
  'src/view/registry.cpp',
  'src/view/idle_inhibitors.cpp',
  'src/input/input_capture.cpp',
  'src/input/input_capture_permissions.cpp',
  'src/input/global_shortcuts.cpp',
  'src/input/global_shortcuts_bridge.cpp',
  'src/input/global_shortcuts_controller.cpp',
  'src/input/global_shortcuts_input.cpp',
  'src/input/global_shortcuts_store.cpp',
  'src/core/file_transfer.cpp',
  'src/core/process.cpp',
  'src/core/process_syscall.cpp',
  'src/core/sd_bus.cpp',
  'src/view/view_capture.cpp',
  'src/view/view_attachment.cpp',
  'src/view/view_chrome.cpp',
  'src/view/popup.cpp',
  'src/view/window_protocols.cpp',
  'src/layer/layer_surface.cpp',
  'src/layer/material/backing.cpp',
  'src/layer/material/group.cpp',
  'src/layer/material/join.cpp',
  'src/layer/material/mask.cpp',
  'src/layer/material/material.cpp',
  'src/layer/material/outline.cpp',
  'src/layer/material/protocol.cpp',
  'src/layer/material/region.cpp',
  'src/layer/material/shell_material.cpp',
  'src/layer/material/stack.cpp',
  'src/layer/material/surface.cpp',
  'src/scene/color_description.cpp',
  'src/scene/surface_colors.cpp',
  'src/scene/glass_shape.cpp',
  'src/scene/surface_blur.cpp',
  'src/scene/surface_shape.cpp',
  'src/scene/update_batch.cpp',
  'src/scene/hint_rect.cpp',
  'src/scene/border_rect.cpp',
  'src/scene/surface_shadow.cpp',
  'src/scene/config_banner.cpp',
  'src/scene/quit_confirm.cpp',
  'src/scene/cheatsheet.cpp',
  'src/scene/text_buffer.cpp',
  'src/scene/shortcut_approval.cpp',
  'src/scene/cairo_buffer.cpp',
  'src/scene/title_bar_icon.cpp',
  'src/scene/tab_bar.cpp',
  'src/scene/ssd_frame.cpp',
  'src/scene/tab_bar_style.cpp',
  'src/scene/tab_label_cache.cpp',
  'src/lock/greeter_process.cpp',
  'src/lock/locked_hint.cpp',
  'src/lock/session_lock.cpp',
  'src/overview/overview.cpp',
  'src/overview/card.cpp',
  'src/overview/card_badge.cpp',
  'src/overview/card_controls.cpp',
  'src/overview/card_drag.cpp',
  'src/overview/card_miniature.cpp',
  'src/overview/desktop_mirrors.cpp',
  'src/overview/filmstrip_navigation.cpp',
  'src/overview/filmstrip_pointer.cpp',
  'src/overview/hidden_desktop.cpp',
  'src/overview/output_presentation.cpp',
  'src/overview/preview_hits.cpp',
  'src/overview/preview_metrics.cpp',
  'src/overview/preview_nodes.cpp',
  'src/overview/shortcut_badges.cpp',
  'src/overview/stage.cpp',
  'src/overview/workspace_background.cpp',
  'src/overview/workspace_strip.cpp',
  'src/overview/zoom.cpp',
  'src/overview/search.cpp',
  'src/overview/app_icons.cpp',
  'src/overview/switcher.cpp',
  'src/overview/window_mirror.cpp',
  'src/overview/surface_mirror.cpp',
  'src/overview/spread.cpp',
  'src/workspace/column_extents.cpp',
  'src/workspace/displaced_home.cpp',
  'src/workspace/drop_target.cpp',
  'src/workspace/floating_arrangement.cpp',
  'src/workspace/floating_stack.cpp',
  'src/workspace/focus_memory.cpp',
  'src/workspace/named_columns.cpp',
  'src/workspace/scratchpad.cpp',
  'src/workspace/scratchpad_away.cpp',
  'src/workspace/scratchpad_backdrop.cpp',
  'src/workspace/scratchpad_fades.cpp',
  'src/workspace/scratchpad_focus.cpp',
  'src/workspace/scratchpad_geometry.cpp',
  'src/workspace/scratchpad_pads.cpp',
  'src/workspace/scratchpad_returns.cpp',
  'src/workspace/scratchpad_roster.cpp',
  'src/workspace/switch_transition.cpp',
  'src/workspace/tab_presenter.cpp',
  'src/workspace/tile_cover.cpp',
  'src/workspace/tile_projection.cpp',
  'src/workspace/view_constraints.cpp',
  'src/workspace/window_commands.cpp',
  'src/workspace/window_focus.cpp',
  'src/workspace/window_resize.cpp',
  'src/workspace/window_transfer.cpp',
  'src/workspace/workspace.cpp',
  'src/workspace/workspace_commands.cpp',
  'src/workspace/workspace_context.cpp',
  'src/workspace/workspace_displacement.cpp',
  'src/workspace/workspace_group.cpp',
  'src/workspace/workspace_handle.cpp',
  'src/workspace/workspace_home.cpp',
  'src/workspace/workspace_inventory.cpp',
  'src/workspace/workspace_layouts.cpp',
  'src/workspace/workspace_occupancy.cpp',
  'src/workspace/workspace_order.cpp',
  'src/workspace/workspace_protocol.cpp',
  'src/workspace/workspace_reflow.cpp',
  'src/workspace/workspace_slide.cpp',
  'src/workspace/workspace_snapshots.cpp',
  'src/workspace/workspace_trees.cpp',
  'src/cli/ipc_client.cpp',
  'src/cli/ipc_print.cpp',
  'src/cli/complete.cpp',
  'src/cli/completion_script.cpp',
  'src/server/event_pacer.cpp',
  'src/server/ipc.cpp',
  'src/server/ipc/config_commands.cpp',
  'src/server/ipc/connection.cpp',
  'src/server/ipc/desktop_snapshots.cpp',
  'src/server/ipc/display_report.cpp',
  'src/server/ipc/frame_waits.cpp',
  'src/server/ipc/handlers.cpp',
  'src/server/ipc/live_effect_inputs.cpp',
  'src/server/ipc/output_commands.cpp',
  'src/server/ipc/permission_commands.cpp',
  'src/server/ipc/session_snapshots.cpp',
  'src/server/ipc/subscriptions.cpp',
  'src/server/ipc/transport.cpp',
  'src/output/output_preview.cpp',
)

if build_harness
  core_sources += files('src/server/ipc/harness_commands.cpp')
endif

if build_xwayland
  core_sources += files(
    'src/input/eis.cpp',
    'src/input/eis_socket.cpp',
    'src/view/xwayland_role.cpp',
    'src/xwayland/frame_extents.cpp',
    'src/xwayland/managed_geometry.cpp',
    'src/xwayland/outputs.cpp',
    'src/xwayland/primary.cpp',
    'src/xwayland/shape.cpp',
    'src/xwayland/unmanaged.cpp',
    'src/xwayland/window.cpp',
    'src/xwayland/xwayland.cpp',
  )
endif

# The ICC characterization unit has two shapes: lcms2 parsing, or an inert
# fallback that reports "ICC unsupported" (mirroring umbrielfx's color_fallback).
if lcms2_dep.found()
  core_sources += files('src/output/colorimetry_icc_lcms2.cpp')
else
  core_sources += files('src/output/colorimetry_icc_fallback.cpp')
endif

umbriel_core_deps = [
  libeis_dep,
  umbrielfx_dep,
  wlroots_dep,
  wayland_server_dep,
  wayland_client_dep,
  wayland_protocols_enums,
  xkbcommon_dep,
  libinput_dep,
  pixman_dep,
  tomlplusplus_dep,
  cairo_dep,
  png_dep,
  pangocairo_dep,
  libdrm_dep,
  libdisplay_info_dep,
  native_drm_policy_deps,
  nlohmann_json_dep,
  layer_shell_protocol_dep,
]
if build_xwayland
  umbriel_core_deps += xcb_deps
endif
if lcms2_dep.found()
  umbriel_core_deps += lcms2_dep
endif

umbriel_core = static_library(
  'umbriel-core',
  core_sources + [
    input_capture_server_h,
    input_capture_protocol_c,
    global_shortcuts_server_h,
    global_shortcuts_protocol_c,
    screen_capture_server_h,
    screen_capture_protocol_c,
    capture_scale_server_h,
    capture_scale_protocol_c,
    output_region_capture_server_h,
    output_region_capture_protocol_c,
    ext_image_capture_source_client_c,
    toplevel_icon_server_h,
    toplevel_icon_protocol_c,
    ext_foreign_toplevel_list_protocol_c,
    toplevel_drag_server_h,
    toplevel_drag_c,
    pointer_gestures_server_h,
    pointer_warp_server_h,
    pointer_warp_protocol_c,
    xdg_shell_client_c,
    color_management_server_h,
    color_management_server_c,
    ext_background_effect_server_h,
    ext_background_effect_server_c,
    overview_search_server_h,
    overview_search_server_c,
    shell_material_server_h,
    shell_material_server_c,
    xdg_output_server_h,
    xdg_output_server_c,
  ],
  include_directories: include_directories('src'),
  link_with: umbriel_pure,
  dependencies: umbriel_core_deps,
)

# A test over compositor code links this and nothing else. It is far heavier than umbriel_pure_dep (umbrielfx, pango, cairo), so prefer the pure layer wherever the
# code under test allows it.
umbriel_core_dep = declare_dependency(
  link_with: umbriel_core,
  include_directories: include_directories('src'),
  dependencies: umbriel_core_deps,
)

# build_info.cpp is the only unit compiled against the generated revision header
# and the version define, and it stays out of umbriel_core so a new commit
# rebuilds one small object and relinks the compositor instead of the library
# every test links.
umbriel = executable(
  'umbriel',
  ['src/main.cpp', 'src/core/build_info.cpp', umbriel_git_revision_h],
  cpp_args: jemalloc_cpp_args + ['-DUMBRIEL_VERSION="' + meson.project_version() + '"'],
  dependencies: [umbriel_core_dep] + jemalloc_deps,
  install: true,
)

# Unit tests and the harness clients check.sh drives.
if build_tests
  subdir('tests')
  alias_target('unit-tests', unit_test_targets)
  alias_target('harness-clients', harness_client_targets)
endif

install_data(
  'data/umbriel.desktop',
  install_dir: get_option('datadir') / 'wayland-sessions',
)

umbriel_session_config = configuration_data()
umbriel_session_config.set('UMBRIEL_INIT', init_system)
umbriel_session_config.set('UMBRIEL_DEFAULT_CONFIG', umbriel_data_dir / 'umbriel/config.toml')
umbriel_session_config.set(
  'UMBRIEL_EXECUTABLE',
  get_option('prefix') / get_option('bindir') / 'umbriel',
)
start_umbriel = configure_file(
  input: 'data/start-umbriel.in',
  output: 'start-umbriel',
  configuration: umbriel_session_config,
  install: true,
  install_dir: get_option('bindir'),
  install_mode: 'rwxr-xr-x',
)
install_symlink(
  'start-umbriel-desktop',
  pointing_to: 'start-umbriel',
  install_dir: get_option('bindir'),
)
if build_tests
  test_launchers = {}
  foreach init_mode : ['all', 'systemd', 'dinit', 'none']
    test_session_config = configuration_data()
    test_session_config.set('UMBRIEL_EXECUTABLE', '/bin/sh')
    test_session_config.set('UMBRIEL_DEFAULT_CONFIG', '/test data/umbriel/config.toml')
    test_session_config.set('UMBRIEL_INIT', init_mode)
    test_launchers += {
      init_mode: configure_file(
        input: 'data/start-umbriel.in',
        output: 'test-start-umbriel-' + init_mode,
        configuration: test_session_config,
      ),
    }
  endforeach
  test(
    'session-launcher',
    find_program('bash'),
    args: [files('tests/session_launcher.sh'), test_launchers['all']],
  )
  test(
    'session-packaging',
    find_program('python3'),
    args: [
      files('tests/session_packaging.py'),
      meson.current_build_dir(),
      init_system,
      test_launchers['all'],
      test_launchers['systemd'],
      test_launchers['dinit'],
      test_launchers['none'],
    ],
  )
endif
if systemd_session_services
  configure_file(
    input: 'data/umbriel.service.in',
    output: 'umbriel.service',
    configuration: umbriel_session_config,
    install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user',
  )
  install_data(
    'data/umbriel-session.target',
    'data/umbriel-shutdown.target',
    install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user',
  )
endif
if dinit_session_services
  install_data(
    'data/dinit/umbriel',
    install_dir: get_option('prefix') / 'lib' / 'dinit.d' / 'user',
    install_tag: 'runtime',
  )
  install_data(
    'data/dinit/umbriel-session',
    install_dir: get_option('prefix') / 'lib' / 'dinit.d' / 'user',
  )
endif

install_data(
  'examples/config.toml',
  install_dir: get_option('datadir') / 'umbriel',
)
# Bundled effect presets: each directory holds the preset's shader and an
# effect.toml that defines it without selecting it. Users include the TOML and
# select the name.
foreach effect : ['animation/reveal', 'animation/squash', 'animation/workspace_wipe', 'border/pulse', 'border/audio', 'backdrop/glass', 'backdrop/liquid-glass', 'window/scanlines', 'screen/vignette', 'cursor/glow', 'cursor/trail', 'cursor/trail-path']
  install_data(
    'examples/effects' / effect / 'shader.glsl',
    'examples/effects' / effect / 'effect.toml',
    install_dir: get_option('datadir') / 'umbriel' / 'effects' / effect,
  )
endforeach
