# Unit tests. Each entry is [name, test sources, extra dependencies]. Every test gets umbriel_pure_dep; add umbriel_core_dep to the third field for a test that
# needs compositor code. Either way a test never lists or recompiles a source.
unit_tests = [
  ['handoff-image', ['unit/handoff_image.cpp'], []],
  ['overview-navigation', ['unit/overview_navigation.cpp'], []],
  ['overview-spread-geometry', ['unit/overview_spread_geometry.cpp'], []],
  ['gesture-physics', ['unit/gesture_physics.cpp'], []],
  ['swipe-binding', ['unit/swipe_binding.cpp'], []],
  ['overview-preview-geometry', ['unit/overview_preview_geometry.cpp'], [umbriel_core_dep]],
  ['region-overlay', ['unit/region_overlay.cpp'], [umbriel_core_dep]],
  ['presented-crop', ['unit/presented_crop.cpp'], []],
  ['scene-node', ['unit/scene_node.cpp'], []],
  ['scene-clip', ['unit/scene_clip.cpp'], [wayland_server_dep]],
  ['scratchpad-inheritance', ['unit/scratchpad_inheritance.cpp'], []],
  ['workspace-displacement', ['unit/workspace_displacement.cpp'], [umbriel_core_dep, wayland_server_dep]],
  ['presentation', ['unit/presentation.cpp'], [umbriel_core_dep]],
  ['animation', ['unit/animation.cpp'], [umbriel_core_dep]],
  ['application-scope', ['unit/application_scope.cpp'], [umbriel_core_dep], [], ['-Wl,--wrap=umbrielCloseRange']],
  ['session-ready', ['unit/session_ready.cpp'], [umbriel_core_dep]],
  ['toplevel-icon', ['unit/toplevel_icon.cpp'], [umbriel_core_dep, wayland_server_dep]],
  ['shader-source', ['unit/shader_source.cpp'], []],
  ['effects', ['unit/effects.cpp'], []],
  ['effect-selection', ['unit/effect_selection.cpp'], []],
  ['window-opacity-blur', ['unit/window_opacity_blur.cpp'], [umbriel_core_dep]],
  ['glass-shape', ['unit/glass_shape.cpp'], [umbriel_core_dep]],
  ['blur-region', ['unit/blur_region.cpp'], [umbriel_core_dep]],
  ['shell-outline', ['unit/shell_outline.cpp'], [umbriel_core_dep]],
  ['value-parse', ['unit/value_parse.cpp'], []],
  ['keybind-parse', ['unit/keybind_parse.cpp'], []],
  ['lid-state', ['unit/lid_state.cpp'], []],
  ['dwell', ['unit/dwell.cpp'], []],
  ['output-enable-overrides', ['unit/output_enable_overrides.cpp'], []],
  ['modifier-tap', ['unit/modifier_tap.cpp'], []],
  ['pending-releases', ['unit/pending_releases.cpp'], []],
  ['keyboard-layout', ['unit/keyboard_layout.cpp'], []],
  [
    'event-pacer',
    ['unit/event_pacer.cpp'],
    [umbriel_core_dep],
    [],
    [
      '-Wl,--wrap=wl_event_loop_add_timer',
      '-Wl,--wrap=wl_event_loop_add_idle',
      '-Wl,--wrap=wl_event_source_timer_update',
    ],
  ],
  ['keyboard-leds', ['unit/keyboard_leds.cpp'], [wayland_server_dep]],
  ['keyboard-state', ['unit/keyboard_state.cpp'], [wayland_server_dep]],
  ['input-capture-geometry', ['unit/input_capture_geometry.cpp'], []],
  ['input-capture-permissions', ['unit/input_capture_permissions.cpp'], [umbriel_core_dep]],
  ['surface-layouts', ['unit/surface_layouts.cpp'], []],
  ['shortcuts-inhibit', ['unit/shortcuts_inhibit.cpp'], []],
  ['shortcut-keysym', ['unit/shortcut_keysym.cpp'], []],
  ['global-shortcut-trigger', ['unit/global_shortcut_trigger.cpp'], []],
  ['global-shortcuts-registry', ['unit/global_shortcuts_registry.cpp'], [umbriel_core_dep]],
  ['global-shortcuts-input', ['unit/global_shortcuts_input.cpp'], [umbriel_core_dep]],
  ['shortcut-approval', ['unit/shortcut_approval.cpp'], [umbriel_core_dep]],
  ['global-shortcuts-store', ['unit/global_shortcuts_store.cpp'], [umbriel_core_dep], [], ['-Wl,--wrap=renameat']],
  ['global-shortcuts-bridge', ['unit/global_shortcuts_bridge.cpp', global_shortcuts_client_h], [umbriel_core_dep]],
  ['xcursor-matcher', ['unit/xcursor_matcher.cpp'], []],
  ['output-direction', ['unit/output_direction.cpp'], []],
  ['hot-edge', ['unit/hot_edge.cpp'], []],
  ['output-identity', ['unit/output_identity.cpp'], []],
  ['output-mode-selection', ['unit/output_mode_selection.cpp'], []],
  ['cursor-plane-pace', ['unit/cursor_plane_pace.cpp'], []],
  ['output-frame-schedule', ['unit/output_frame_schedule.cpp'], []],
  ['output-vrr-transition', ['unit/output_vrr_transition.cpp'], []],
  ['output-direct-scanout', ['unit/output_direct_scanout.cpp'], []],
  ['scanout-surface', ['unit/scanout_surface.cpp'], [umbriel_core_dep]],
  [
    'acquire-barriers',
    ['unit/acquire_barriers.cpp'],
    [umbriel_core_dep],
    [],
    [
      '-Wl,--wrap=wl_event_loop_add_fd',
      '-Wl,--wrap=wlr_buffer_get_dmabuf',
      '-Wl,--wrap=fx_renderer_ignores_implicit_fences',
      '-Wl,--wrap=ioctl',
      '-Wl,--wrap=umbrielfx_linux_drm_syncobj_state_acquire_point',
      '-Wl,--wrap=umbrielfx_linux_drm_syncobj_state_release_point',
    ],
  ],
  ['output-hdr-transition', ['unit/output_hdr_transition.cpp'], []],
  ['output-connector-hdr-state', ['unit/output_connector_hdr_state.cpp'], []],
  ['output-format-sequence', ['unit/output_format_sequence.cpp'], []],
  ['output-gamma-transition', ['unit/output_gamma_transition.cpp'], []],
  ['hdr-metadata', ['unit/hdr_metadata.cpp'], [umbriel_core_dep]],
  # Client-ICC cases skip at runtime when lcms2 is absent at build time.
  ['color-description', ['unit/color_description.cpp'], [umbriel_core_dep]],
  # ICC cases skip at runtime when lcms2 is absent at build time.
  ['colorimetry', ['unit/colorimetry.cpp'], [umbriel_core_dep]],
  ['hdr-format', ['unit/hdr_format.cpp'], []],
  ['sdr-format', ['unit/sdr_format.cpp'], []],
  ['spatial-focus', ['unit/spatial_focus.cpp'], []],
  ['layout-struts', ['unit/layout_struts.cpp'], []],
  ['layout-motion', ['unit/layout_motion.cpp'], []],
  ['scrolling-layout', ['unit/scrolling_layout.cpp'], []],
  ['dwindle-layout', ['unit/dwindle_layout.cpp'], []],
  ['master-layout', ['unit/master_layout.cpp'], []],
  ['stacking-layout', ['unit/stacking_layout.cpp'], []],
  ['tabbed-layout', ['unit/tabbed_layout.cpp'], []],
  ['tile-edge', ['unit/tile_edge.cpp'], []],
  ['cheatsheet-rows', ['unit/cheatsheet_rows.cpp'], []],
  ['text-buffer', ['unit/text_buffer.cpp'], [umbriel_core_dep]],
  ['shortcut-labels', ['unit/shortcut_labels.cpp'], []],
  ['border-ring', ['unit/border_ring.cpp'], []],
  ['ssd-frame-geometry', ['unit/ssd_frame_geometry.cpp'], []],
  ['title-bar-icon', ['unit/title_bar_icon.cpp'], [umbriel_core_dep]],
  ['floating', ['unit/floating.cpp'], []],
  ['window-region', ['unit/window_region.cpp'], []],
  ['drag-physics', ['unit/drag_physics.cpp'], []],
  ['preset-cycle', ['unit/preset_cycle.cpp'], []],
  ['maximize', ['unit/maximize.cpp'], []],
  ['deferred-unfullscreen', ['unit/deferred_unfullscreen.cpp'], []],
  ['popup-constraint', ['unit/popup_constraint.cpp'], []],
  ['config-section', ['unit/config_section.cpp'], []],
  ['config-change', ['unit/config_change.cpp'], []],
  ['config-schema', ['unit/config_schema.cpp'], [umbriel_core_dep]],
  [
    'config-load',
    ['unit/config_load.cpp'],
    [umbriel_core_dep],
    [
      '-DUMBRIEL_EXAMPLE_CONFIG="' + meson.project_source_root() / 'examples/config.toml' + '"',
      '-DUMBRIEL_SOURCE_ROOT="' + meson.project_source_root() + '"',
    ],
  ],
  ['allocator-policy', ['unit/allocator_policy.cpp'], []],
  ['display-gpu-allocators', ['unit/display_gpu_allocators.cpp'], [umbriel_core_dep]],
  ['drm-policy', ['unit/drm_policy.cpp'], []],
  ['config-watcher', ['unit/config_watcher.cpp'], [umbriel_core_dep]],
  ['action-registry', ['unit/action_registry.cpp'], [umbriel_core_dep]],
  ['completion', ['unit/completion.cpp'], [umbriel_core_dep]],
  ['ipc-commands', ['unit/ipc_commands.cpp'], [umbriel_core_dep]],
  ['config-resolve', ['unit/config_resolve.cpp'], []],
  # Reads docs/user/actions.md from the source tree: the doc's tables are generated from the same spec strings the CLI
  # prints, so the compiled table and the page cannot drift apart unnoticed.
  [
    'docs-actions',
    ['unit/docs_actions.cpp'],
    [],
    ['-DUMBRIEL_DOCS_ACTIONS_MD="' + meson.project_source_root() / 'docs/user/actions.md' + '"'],
  ],
]

if build_xwayland
  unit_tests += [
    ['xwayland-outputs', ['unit/xwayland_outputs.cpp'], [umbriel_core_dep]],
    ['xwayland-xsettings', ['unit/xwayland_xsettings.cpp'], []],
    ['xwayland-extents', ['unit/xwayland_extents.cpp'], []],
    ['xwayland-wm-icon', ['unit/xwayland_wm_icon.cpp'], []],
    ['eis-socket', ['unit/eis_socket.cpp'], [umbriel_core_dep, wayland_server_dep]],
  ]
endif

if native_drm_policy_supported
  # Meson enables 64-bit file offsets; glibc redirects stat to stat64.
  stat_symbol = is_glibc ? 'stat64' : 'stat'
  unit_tests += [
    ['backend-manager', ['unit/backend_manager.cpp'], [umbriel_core_dep], [], ['-Wl,--wrap=' + stat_symbol]],
  ]
endif

if wlr_has_drm_backend
  unit_tests += [
    ['drm-lease', ['unit/drm_lease.cpp'], [umbriel_core_dep]],
  ]
endif

unit_test_targets = []
foreach unit_test : unit_tests
  # Optional compile and link args for tests needing paths, flags, or device I/O wrappers.
  unit_test_args = unit_test.length() > 3 ? unit_test[3] : []
  unit_test_link_args = unit_test.length() > 4 ? unit_test[4] : []
  test_exe = executable(
    unit_test[0] + '-test',
    unit_test[1],
    include_directories: include_directories('unit'),
    dependencies: [umbriel_pure_dep] + unit_test[2],
    cpp_args: unit_test_args,
    link_args: unit_test_link_args,
  )
  unit_test_targets += test_exe
  # Config-load also validates the packaged example, including out-of-tree builds.
  test(unit_test[0], test_exe, workdir: meson.project_source_root())
endforeach

test(
  'validate-config',
  find_program('validate_config.sh'),
  args: [umbriel],
)

# Only the stand-in login service needs the sd-bus development files.
test_systemd = dependency('libsystemd', version: '>=243', required: false)
dbus_run_session = find_program('dbus-run-session', required: false)
if test_systemd.found() and dbus_run_session.found()
  locked_hint_test = executable(
    'locked-hint-test',
    'locked_hint.cpp',
    dependencies: [umbriel_core_dep, test_systemd],
  )
  unit_test_targets += locked_hint_test
  test('locked-hint', dbus_run_session, args: ['--', locked_hint_test])
endif

# Harness helper, not a unit test: drives virtual pointer and modifier input against a running compositor. The headless backend has no input devices, so protocol
# input is the only way to exercise pointer hit-testing and grabs.
pointer_client = executable(
  'pointer-client',
  [
    'harness/clients/pointer_client.cpp',
    virtual_pointer_client_h,
    virtual_pointer_client_c,
    virtual_keyboard_client_h,
    virtual_keyboard_client_c,
  ],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

pointer_modifiers_client = executable(
  'pointer-modifiers-client',
  [
    'harness/clients/pointer_modifiers_client.cpp',
    input_method_client_h, input_method_client_c,
    ext_session_lock_client_h, ext_session_lock_client_c,
    virtual_pointer_client_h, virtual_pointer_client_c,
    virtual_keyboard_client_h, virtual_keyboard_client_c,
    layer_shell_client_h, layer_shell_client_c, xdg_shell_client_c,
  ],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

# Harness helper that checks deferred virtual-keyboard keymaps as seen by regular wl_keyboard clients.
keyboard_keymap_client = executable(
  'keyboard-keymap-client',
  [
    'harness/clients/keyboard_keymap_client.cpp',
    virtual_keyboard_client_h,
    virtual_keyboard_client_c,
  ],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

# Harness helper that reproduces the keyboard ownership of a real input method.
input_method_client = executable(
  'input-method-client',
  [
    'harness/clients/input_method_client.cpp',
    input_method_client_h,
    input_method_client_c,
    virtual_keyboard_client_h,
    virtual_keyboard_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that owns a mapped surface and initiates a data-device drag.
drag_client = executable(
  'drag-client',
  [
    'harness/clients/drag_client.cpp',
    toplevel_drag_client_h, toplevel_drag_c,
    layer_shell_client_h, layer_shell_client_c,
    xdg_shell_client_h, xdg_shell_client_c,
    xdg_activation_client_h, xdg_activation_client_c,
  ],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

# Harness helper that reserves an exclusive zone on a named output. Output
# restoration checks use it to reproduce a panel returning after windows do.
layer_client = executable(
  'layer-client',
  [
    'harness/clients/layer_client.cpp',
    foreign_toplevel_client_h,
    foreign_toplevel_client_c,
    ext_background_effect_client_h, ext_background_effect_client_c,
    xdg_activation_client_h,
    xdg_activation_client_c,
    layer_shell_client_h,
    layer_shell_client_c,
    xdg_shell_client_h,
    xdg_shell_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that decorates layer surfaces and popups through umbriel_shell_material_v1, driven over stdin.
shell_material_client = executable(
  'shell-material-client',
  [
    'harness/clients/shell_material_client.cpp',
    shell_material_client_h,
    shell_material_server_c,
    layer_shell_client_h,
    layer_shell_client_c,
    xdg_shell_client_h,
    xdg_shell_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that checks whether a Wayland global is visible to a newly
# connected client.
global_client = executable(
  'global-client',
  [
    'harness/clients/global_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    xdg_decoration_client_h,
    xdg_decoration_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that sets the regular clipboard through the legacy data-control
# protocol and receives it through the standardized replacement.
data_control_client = executable(
  'data-control-client',
  [
    'harness/clients/data_control_client.cpp',
    wlr_data_control_client_h,
    wlr_data_control_client_c,
    ext_data_control_client_h,
    ext_data_control_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that reports the active workspace through ext-workspace-v1.
workspace_client = executable(
  'workspace-client',
  ['harness/clients/workspace_client.cpp', ext_workspace_client_h, ext_workspace_client_c],
  dependencies: [wayland_client_dep],
)

# Harness helper that checks the output membership advertised for a foreign
# toplevel, including while its workspace is inactive.
foreign_toplevel_client = executable(
  'foreign-toplevel-client',
  [
    'harness/clients/foreign_toplevel_client.cpp',
    foreign_toplevel_client_h,
    foreign_toplevel_client_c,
  ],
  dependencies: [wayland_client_dep],
)

screenshot_client = executable(
  'screenshot-client',
  [
    'harness/clients/screenshot_client.cpp',
    screen_capture_client_h,
    screen_capture_protocol_c,
    ext_foreign_toplevel_list_protocol_c,
  ],
  dependencies: [wayland_client_dep],
)

toplevel_icon_deps = [wayland_client_dep, libdrm_dep]
if build_xwayland
  toplevel_icon_deps += [xcb_dep]
endif
toplevel_icon_client = executable(
  'toplevel-icon-client',
  [
    'harness/clients/toplevel_icon_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    xdg_toplevel_icon_client_h,
    xdg_toplevel_icon_client_c,
    ext_foreign_toplevel_list_client_h,
    ext_foreign_toplevel_list_protocol_c,
    toplevel_icon_client_h,
    toplevel_icon_protocol_c,
  ],
  dependencies: toplevel_icon_deps,
)

# Harness helper that unmaps its toplevel on a close request without destroying
# it, so the compositor keeps the View registered but unmapped.
unmap_client = executable(
  'unmap-client',
  [
    'harness/clients/unmap_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    xdg_activation_client_h,
    xdg_activation_client_c,
    xdg_toplevel_tag_client_h,
    xdg_toplevel_tag_client_c,
    xdg_dialog_client_h,
    xdg_dialog_client_c,
    xdg_foreign_client_h,
    xdg_foreign_client_c,
    content_type_client_h,
    content_type_client_c,
    color_management_client_h,
    color_management_client_c,
    tearing_control_client_h,
    tearing_control_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that creates a grabbed XDG popup and reports its dismissal.
popup_client = executable(
  'popup-client',
  ['harness/clients/popup_client.cpp', xdg_shell_client_h, xdg_shell_client_c],
  dependencies: [wayland_client_dep],
)

# Harness helper whose whole content is drawn by a full-window desynchronized
# wl_subsurface, the way Firefox presents its chrome and web content.
subsurface_client = executable(
  'subsurface-client',
  ['harness/clients/subsurface_client.cpp', xdg_shell_client_h, xdg_shell_client_c],
  dependencies: [wayland_client_dep],
)

# Harness helper that renders one buffer at the preferred fractional scale and
# publishes its logical size through wp_viewporter, the way a fractional-scale
# aware toolkit does.
fractional_client = executable(
  'fractional-client',
  [
    'harness/clients/fractional_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    viewporter_client_h,
    viewporter_client_c,
    fractional_scale_client_h,
    fractional_scale_client_c,
    legacy_decoration_client_h,
    legacy_decoration_client_c,
    xdg_decoration_client_h,
    xdg_decoration_client_c,
    xdg_foreign_client_h,
    xdg_foreign_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that maps one explicitly synchronized dmabuf, unmaps it, and
# waits for the compositor to signal the buffer's release point.
syncobj_client = executable(
  'syncobj-client',
  [
    'harness/clients/syncobj_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    linux_dmabuf_client_h,
    linux_dmabuf_client_c,
    linux_drm_syncobj_client_h,
    linux_drm_syncobj_client_c,
  ],
  dependencies: [wayland_client_dep, libdrm_dep, dependency('gbm')],
)

# Harness helper that keeps an idle inhibitor attached to a mapped toplevel and
# reports when the compositor starts honoring its idle notification.
idle_inhibit_client = executable(
  'idle-inhibit-client',
  [
    'harness/clients/idle_inhibit_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    idle_inhibit_client_h,
    idle_inhibit_client_c,
    ext_idle_notify_client_h,
    ext_idle_notify_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that holds an ext-idle-notification and reports when it idles
# and resumes.
idle_notify_client = executable(
  'idle-notify-client',
  [
    'harness/clients/idle_notify_client.cpp',
    ext_idle_notify_client_h,
    ext_idle_notify_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that locks the session through ext-session-lock and unlocks it
# on demand, so checks can compare compositor state across a real lock cycle.
lock_client = executable(
  'lock-client',
  [
    'harness/clients/lock_client.cpp',
    ext_session_lock_client_h,
    ext_session_lock_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness wrapper that runs another Wayland client through a committed
# security-context listener.
security_context_client = executable(
  'security-context-client',
  [
    'harness/clients/security_context_client.cpp',
    security_context_client_h,
    security_context_client_c,
  ],
  dependencies: [wayland_client_dep],
)

color_feedback_client = executable(
  'color-feedback-client',
  [
    'harness/clients/color_feedback_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    color_management_client_h,
    color_management_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that asks for backdrop blur through ext_background_effect_v1 and applies regions on demand.
background_effect_client = executable(
  'background-effect-client',
  [
    'harness/clients/background_effect_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    ext_background_effect_client_h,
    ext_background_effect_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that logs the seat input events a window receives, for input state checks.
seat_log_client = executable(
  'seat-log-client',
  [
    'harness/clients/seat_log_client.cpp',
    constraint_client_protocols,
    pointer_warp_client_h,
    pointer_warp_protocol_c,
    xdg_shell_client_h,
    xdg_shell_client_c,
    xdg_foreign_client_h,
    xdg_foreign_client_c,
    keyboard_shortcuts_inhibit_client_h,
    keyboard_shortcuts_inhibit_client_c,
    text_input_client_h,
    text_input_client_c,
  ],
  dependencies: [wayland_client_dep],
)

if build_xwayland
  # Harness helper that maps an X11 window, logs its keyboard events, and
  # reports the X input focus together with the root active-window property.
  xwayland_focus_client = executable(
    'xwayland-focus-client',
    ['harness/clients/xwayland_focus_client.cpp'],
    dependencies: [xcb_dep],
  )

  xwayland_output_client = executable(
    'xwayland-output-client',
    ['harness/clients/xwayland_output_client.cpp'],
    dependencies: [xcb_dep, xcb_randr_dep, nlohmann_json_dep],
  )

  # An idle X11 client for controlled first-buffer and association ordering.
  xwayland_association_client = executable(
    'xwayland-association-client',
    ['harness/clients/xwayland_association_client.cpp'],
    dependencies: [xcb_dep],
  )

  xwayland_dialog_client = executable(
    'xwayland-dialog-client',
    ['harness/clients/xwayland_dialog_client.cpp'],
    dependencies: [xcb_dep, dependency('xcb-xfixes'), dependency('xcb-xinput')],
  )

  xwayland_popup_client = executable(
    'xwayland-popup-client',
    ['harness/clients/xwayland_popup_client.cpp'],
    dependencies: [xcb_dep, xcb_icccm_dep],
  )

  xwayland_input_client = executable(
    'xwayland-input-client',
    ['harness/clients/xwayland_input_client.cpp'],
    dependencies: [xcb_dep, dependency('xcb-xtest')],
  )

  ei_peer_client = executable(
    'ei-peer-client',
    ['harness/clients/ei_peer_client.cpp'],
    dependencies: [dependency('libei-1.0', version: '>=1.3')],
  )

  # Eager X11 selection reader and owner for clipboard focus transitions.
  xwayland_selection_client = executable(
    'xwayland-selection-client',
    ['harness/clients/xwayland_selection_client.cpp'],
    dependencies: [xcb_dep, dependency('xcb-xfixes')],
  )

  # ARGB windows whose bounding and input shapes change independently.
  xwayland_shape_client = executable(
    'xwayland-shape-client',
    ['harness/clients/xwayland_shape_client.cpp'],
    dependencies: [xcb_dep, xcb_shape_dep],
  )

  # Harness pair that proves only Xwayland-owned theme cursor surfaces are
  # promoted to compositor Xcursors. The X11 fixture also supplies an unmatched
  # custom cursor, while the native fixture supplies matching theme pixels as an
  # ownership control.
  xwayland_cursor_client = executable(
    'xwayland-cursor-client',
    ['harness/clients/xwayland_cursor_client.cpp'],
    dependencies: [xcb_dep, dependency('xcb-render'), wlroots_dep],
  )

  # Presents full-window pixmaps back to back through X Present and logs each completion, so a check can measure the
  # frame-callback rate Xwayland sees for a window.
  xwayland_present_client = executable(
    'xwayland-present-client',
    ['harness/clients/xwayland_present_client.cpp'],
    dependencies: [xcb_dep, dependency('xcb-present')],
  )

  # Reads the XSETTINGS manager's selection and settings property on DISPLAY.
  xsettings_client = executable(
    'xsettings-client',
    ['harness/clients/xsettings_client.cpp'],
    dependencies: [xcb_dep],
  )
endif

wayland_cursor_client = executable(
  'wayland-cursor-client',
  ['harness/clients/wayland_cursor_client.cpp', xdg_shell_client_h, xdg_shell_client_c],
  dependencies: [wayland_client_dep, wlroots_dep],
)

# Harness helper that sends complete test or apply transactions through
# wlr-output-management, including logical output disable and re-enable.
output_management_client = executable(
  'output-management-client',
  [
    'harness/clients/output_management_client.cpp',
    output_mgmt_client_h,
    output_mgmt_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that counts, bounds, and samples screenshot pixels for checks.
pixel_probe = executable(
  'pixel-probe',
  ['harness/clients/pixel_probe.cpp'],
  dependencies: [cairo_dep],
  # Checks call it for every captured frame; a debug build of the per-pixel loop would cost more than the capture.
  override_options: ['optimization=2'],
)

# Harness helper that captures one output through ext-image-copy-capture and reports every delivered frame;
# --cursor also asks for cursor metadata, which is what the compositor gates capture pacing on. --window ID captures
# a window instead, the way a portal window cast does.
capture_client = executable(
  'capture-client',
  [
    'harness/clients/capture_client.cpp',
    ext_image_capture_source_client_h,
    ext_image_capture_source_client_c,
    ext_image_copy_capture_client_h,
    ext_image_copy_capture_client_c,
    capture_scale_client_h,
    capture_scale_protocol_c,
    output_region_capture_client_h,
    output_region_capture_protocol_c,
    linux_dmabuf_client_h,
    linux_dmabuf_client_c,
    ext_foreign_toplevel_list_client_h,
    ext_foreign_toplevel_list_protocol_c,
  ],
  dependencies: [wayland_client_dep, libdrm_dep, dependency('gbm')],
)

# Uses real backend devices in an isolated compositor to verify physical consent.
input_capture_compositor = executable(
  'input-capture-compositor',
  ['harness/clients/input_capture_compositor.cpp'],
  dependencies: [umbriel_core_dep],
)
input_capture_client = executable(
  'input-capture-client',
  ['harness/clients/input_capture_client.cpp', input_capture_client_h, input_capture_protocol_c],
  dependencies: [wayland_client_dep, dependency('libei-1.0', version: '>=1.3')],
)
global_shortcuts_client = executable(
  'global-shortcuts-client',
  ['harness/clients/global_shortcuts_client.cpp', global_shortcuts_client_h],
  dependencies: [umbriel_core_dep],
)

harness_client_targets = [
  input_capture_compositor,
  input_capture_client,
  global_shortcuts_client,
  color_feedback_client,
  background_effect_client,
  pixel_probe,
  capture_client,
  pointer_client,
  pointer_modifiers_client,
  keyboard_keymap_client,
  input_method_client,
  drag_client,
  layer_client,
  shell_material_client,
  global_client,
  screenshot_client,
  data_control_client,
  workspace_client,
  foreign_toplevel_client,
  toplevel_icon_client,
  unmap_client,
  popup_client,
  subsurface_client,
  fractional_client,
  syncobj_client,
  idle_inhibit_client,
  idle_notify_client,
  lock_client,
  security_context_client,
  seat_log_client,
  wayland_cursor_client,
  output_management_client,
]

if build_xwayland
  harness_client_targets += [
    xwayland_focus_client,
    xwayland_output_client,
    xwayland_association_client,
    xwayland_dialog_client,
    xwayland_popup_client,
    xwayland_input_client,
    ei_peer_client,
    xwayland_selection_client,
    xwayland_shape_client,
    xwayland_cursor_client,
    xwayland_present_client,
    xsettings_client,
  ]
endif
