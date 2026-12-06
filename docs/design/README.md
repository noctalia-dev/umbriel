# Maintainer design notes

The main documentation explains how to configure and use Umbriel. The notes in this directory preserve detailed contracts and implementation constraints for people changing the compositor.

Start with the user guide when a detail affects configuration or normal use. Use a design note when the detail explains state transitions, subsystem boundaries, or regression-sensitive behavior.

- [Architecture and ownership](architecture.md)
- [Configuration reload](configuration-reload.md)
- [Effects](effects.md)
- [Client-requested background blur](background-effect.md)
- [Audio shader input](audio-shader-input.md)
- [Workspace lifecycle](workspace-lifecycle.md)
- [Live workspace reveal](workspace-reveal.md)
- [Overview rendering](overview-rendering.md)
- [Touchpad gestures](touchpad-gestures.md)
- [Toplevel data drags](toplevel-drag.md)
- [Border rendering](border-rendering.md)
- [Render performance](render-performance.md)
- [Automatic HDR color feedback](automatic-hdr.md)
- [Color management](color-management.md)
- [Xwayland input stability](xwayland-input-stability.md)
- [Xwayland input emulation](input-emulation.md)
- [Portal input capture](input-capture.md)
- [Global shortcut routing](global-shortcuts.md)
- [Client buffer constraints](client-buffer-constraints.md)
- [Scene helper ownership](scene-helper-ownership.md)
- [DRM GPU exclusion](drm-device-policy.md)

## Pull request template checks

The canonical pull request checklist is in [`.github/PULL_REQUEST_TEMPLATE.md`](../../.github/PULL_REQUEST_TEMPLATE.md). Keep `MANDATORY_CHECKLIST_ITEMS` in [the enforcement script](../../.github/workflows/scripts/enforce-pr-template.py) aligned with that wording when the template changes. `just test-workflows` checks acceptance of the actual template with both unchecked and completed checklists.

## Harness-only IPC

`settle`, `clock-freeze`, `clock-advance`, `clock-resume`, `renderer-recover`, `animation-capture-fail`, `blur-composite-split`, `event-pacing-hold`, `swipe-test`, and `effect-frames` exist for `tests/harness` and are compiled only with the `harness` option (auto: debug builds). The harness also drives hotplug through `output-create` and `output-destroy`, which every build ships for [virtual outputs](../user/outputs.md#virtual-outputs). `settle` replies once no animation is running, no workspace has an arrange pending, every mapped window has acknowledged and committed its latest configure, and every output has drawn a frame since the request; it errors after 30 seconds.

Every animation ticks from `Server::animationClockMsec`. `clock-freeze` stops it, `clock-advance <ms>` moves it forward and replies once every output has drawn a frame at the new time, and `clock-resume` continues from the frozen time so animation time never runs backwards. An animation that starts while frozen counts from the frozen instant. Frozen time does not reach clients, input timestamps, or compositor timers. While an animation runs on the frozen clock, `settle` replies with an error at the next output frame. `renderer-recover` emits two consecutive notifications through the renderer's real mutable lost signal. The recovery check uses them to assert that one deferred renderer replacement completes and draws a new frame. `effect-frames` reports, per output, how many drawn frames advanced persistent effects' time and how many effect instances currently need frames of their own. `blur-composite-split on` makes backdrop blur store its full-resolution result and composite it as a texture instead of drawing it straight into the target, and `off` restores the direct draw; both redraw every output and reply once each has drawn, so a check can compare the two at one frozen instant. `event-pacing-hold on` opens a pacing interval on every paced event family and keeps it open past its timer, so a change waits for `off`, which ends the interval and sends whatever waited. A check uses it to act between a change and its event without racing the 16 ms interval.

## Pointer drag completion

A client data-device drag temporarily replaces normal pointer delivery with a seat grab. When the initiating button release ends that grab, `Cursor::processButton` reruns pointer motion at the unchanged layout position. This is required even when the pointer did not move: clients use the fresh surface-local input to recalculate hover state and restore their cursor image. When `follows_mouse` is enabled, the same refresh selects a different window under the pointer and restores keyboard focus there after the drag grab ends. An accepted drop focuses its target window regardless of `follows_mouse`; an unaccepted drop replays the previously activated view. While the grab remains active, holding the pointer near a scrolling strip edge moves the layout on a delayed timer. Scene refreshes route enter and motion through the grab as each frame settles, allowing a newly revealed client to become the drop target without physical pointer motion. A compositor window move drives the same timer; the post-arrange refresh then recomputes its drop target instead of replaying client pointer focus.

The short-drag cursor refresh is covered by [`drag/external_drag.sh`](../../tests/harness/checks/drag/external_drag.sh), and cross-window drop focus with `follows_mouse` disabled is covered by [`drag/data_drag_hover_focus.sh`](../../tests/harness/checks/drag/data_drag_hover_focus.sh). Edge scrolling and stationary drop-target retargeting are covered by [`drag/data_drag_edge_scroll.sh`](../../tests/harness/checks/drag/data_drag_edge_scroll.sh), and the same behavior for compositor window moves by [`drag/move_drag_edge_scroll.sh`](../../tests/harness/checks/drag/move_drag_edge_scroll.sh).
