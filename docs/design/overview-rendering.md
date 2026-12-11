# Overview rendering

This note records rendering and interaction details that are too specific for the main configuration guide but remain part of Umbriel's observable behavior.

## Live content

The window spread is another projection of the same cards. Source owners stay attached to their original outputs and workspaces; card trees live under one spread tree above all per-output backgrounds, and each card clips itself to its owner output, joined by the invoking output when it is gathered there, so a column parked past an output's edge never draws on a neighbouring monitor. Each card interpolates from its world box plus a workspace-axis offset into a fitted cell. The assignment minimizes total Euclidean center travel. Selection stays local until activation, while client commits, presentation feedback, explicit-sync release points, blur, and persistent effects use the existing card path. Effects and chrome use the destination output and per-card scale. Output loss closes the spread before its owners are invalidated. Layout runs through two hooks per mode: `workspaceCardPose` / `spreadCardPose` place a card, and `layoutWorkspaceBackgrounds` / `layoutSpreadBackground` place the rows; both overviews share the card controls (close button, title pill) and the row fill and mirror placement.

The spread keeps real wallpaper layers stationary, dims every output, and hides the real window trees including pinned windows. Minimized and inactive-workspace cards fade over the first quarter of their travel, so a virtual origin overlapping a physical monitor cannot show a hidden window at progress zero. Grid changes animate separately from the opening progress. Unmapped spread cards are removed immediately and surviving cards reflow.

Overview cards display live window content. The real workspace windows are hidden while the overview is open. Wheel steps move one workspace at a time, while touchpad navigation drags the previews and selects on release. Configured focus actions retain their layout-specific behavior.

Wheel steps along a scrolling strip record the selected column's activation direction before snapping it into view. `on_overflow` judges the neighbor that focus came from; fullscreen and maximize transitions retain that direction.

Transparent windows keep their window-rule blur throughout the zoom transition.

Top- and overlay-layer panels and their popups remain interactive in overview. After the last pointer button is released, pointer focus follows the surface under the cursor using the same panel passthrough policy as pointer motion. Releasing over a panel retains its pointer position through the pointer frame, so menus opened from that release stay anchored to the click. Releasing over the inert desktop clears client focus, and a dragged overview card continues to own the pointer.

## Touchpad navigation

Two-finger scrolling and three-finger swipes reach the same `OverviewNavigation` state: deltas in content direction, one locked axis after 16 units of travel, and a release that projects the travel under the deceleration in `SwipeTracker` and rounds it onto the nearest row. Neither stream commits a workspace before its release. The physics they share with the workspace switch and the overview open and close is in [Touchpad gestures](touchpad-gestures.md).

The two streams carry different travel distances because libinput reports swipes as pointer-accelerated motion and finger scrolling as raw scroll units. One workspace is 300 units of swipe, matching the workspace switch outside the overview, and 500 units of finger scrolling; one viewport of strip panning is 1200 and 500 respectively. Distances scale with the settled preview zoom rather than the zoom in flight, so a gesture that starts during the opening animation travels the same distance as one that starts after it.

The filmstrip is one `AnimatedValue` per output, in workspace rows. Every source moves it the same way through `Overview::animateRow`, which uses `[animation.overview] workspace_curve`: a spring curve settles from the current position through `AnimatedValue::settleSpring`, carrying the release velocity scaled by the rubber-band derivative at the release point; any other curve runs over `duration_ms` from rest. A gesture in flight snaps the value each frame, which also stops a settle still running on that output. Settled preview origins and gaps use an integral logical-pixel grid (`overview/preview_geometry.h`). The analytic spring remains in control while its position and velocity energy could still cross a pixel boundary. Once that complete envelope is strictly below half a logical pixel, the solver stops at its target. The projected preview already rounds to that same target pixel, so stopping is invisible and cannot introduce a faster terminal step. Larger release motion and configured bounce remain intact.

## Animation ownership

Cards use separate scene buffers because the overview scales and clips each window into a workspace preview. They do not own a second window animation state. Every `View` remains the authority for its currently presented position, size, and opacity, including for a hidden workspace while the overview is open. The overview projects that presented box through `Overview::previewBox` and its zoom. Card borders consume the same presented opacity as their window content, so map fades and window-rule opacity cannot reveal a ring ahead of its surface.

Only overview-specific motion lives in `Overview`: opening and closing zoom, filmstrip scrolling, card dragging, and drop hints. Layout movement, resize, and fade transitions continue to advance in `View`, so the overview and the normal workspace cannot settle through different paths.

Selecting a card focuses it before the closing zoom starts. The overview still withholds keyboard input until teardown, while a scrolling layout can begin revealing the selected column on the same frame and animation timeline as the zoom. The close therefore lands directly on the selected column instead of starting a second movement afterwards.

Configured keybinds continue to dispatch during the closing zoom. A later focus or workspace selection replaces the card that initiated the close as the landing target. Workspace retargets use a separate animation value, so repeated navigation cannot extend the zoom deadline. A row scroll still travelling when the zoom lands carries on as a real workspace slide instead of stopping at teardown.

A spring `curve` runs the opening and closing zoom through `AnimatedValue::settleSpring`, and `Overview::tickAnimations` ends it with `finishSpringTail` once its remaining motion is under half a logical pixel. `Overview::zoomPixelsPerUnit` supplies that scale: half the largest output extent per unit of zoom for a close, plus one row step for an open, whose end shows the neighbouring rows. In the window spread it is the longest card path from desktop box to grid cell. Both modes share `[animation.overview]`.

Window shadows and pinned windows fade with `Overview::desktopChromeAlpha`, from 1 on the desktop to 0 at the first 10% of overview progress. Each card draws a copy of its view's shadow node scaled by the zoom, kept in the output's `tileShadows` tree when the workspace pools that shadow below its tiles and under the card otherwise. Pinned windows, which have no card, stay live over the filmstrip through `View::setOverviewOpacity`. A close therefore restores both while the zoom is still settling, and the teardown swap changes no pixel.

A visible scratchpad is dismissed when the overview opens, and it leaves as a card rather than as a live layer. A pad arranges its members in a workspace of its own, outside every output's inventory, and that workspace is not a row of the strip: `Overview::populatePadCards` gives every presenting member a card in the row of the workspace the pad covered, marked `transient`, whatever layout places the members inside the pad. `workspaceCardPose`/`layoutCard` drive that card's alpha with `fadeFrom * (1 - progress)`, where `fadeFrom` is the member's presented opacity at the moment the pad was hidden, so the card projects the pad's own arrangement — floating windows or tiles — into that preview. The opening animation is the parent and the pad's fade is what it does inside that workspace, so the fade has the opening's length by construction and the preview scales the pad exactly as it scales the windows beside it. Content, chrome, border and shadow share that alpha because they are one card image, which per-surface opacity on the live view could not do. A transient card is never badged, dragged or dropped on and wears no close button or title pill, though in the workspace overview it owns the pointer while it is still visible so a press cannot reach the workspace card it hides. It follows the covered row when the workspace inventory shifts, and a member that leaves its pad while the opening runs (a pin, a restore) drops its card so the live window can show instead. It is dropped when the opening settles or the overview tears down. The pad's dim moves into the same preview: `Overview::OutputState::pad.dimRect` sits above the workspace cards and below the pad's own, the order the real scene uses, and fades from `[animation.scratchpad] dim` to zero with the same progress. Drawing anything of the pad under the filmstrip cannot work, because every preview covers it and only the pad's margins would show. The spread has no preview to fold a pad into: there the card takes no grid cell, `spreadCardPose` fades it in place at its own position over the same progress, and `transientAt` stands down so a press reaches the card beneath.

Unmap is the one transition that cannot remain live because the client buffer may disappear immediately. Before removing an unmapped card, the overview freezes its already-scaled buffers and borders into a scene snapshot. That tree uses the same `Server::CloseSnapshot` animation owner, `windows_out` timing and effect, and starting buffer opacity as a close on the normal workspace. It keeps the captured card geometry while the remaining cards reflow independently. Overview owns only the projection into card coordinates, not a separate close timeline. The `overview` event controls entering and leaving overview, not the close of an individual card.

## Decoration and clipping

Cards carry the same inner border, outer border, and corner radius as their windows. These values scale with the card. Every surface of a card rounds against the card's content box, the rule live windows use, so a client that draws its corners from a subsurface keeps them rounded in the thumbnail.

Persistent border and window shaders, including inner border overlays, receive dimensions and corner radii before overview zoom. Their pixel-sized details and border light spread therefore shrink with the card. `umbriel_scale` includes both output scale and overview zoom, keeping rounded masks one buffer pixel soft. Close snapshots retain the card's effect scale.

Each output's overview tree carries a `wlr_scene_tree_set_clip` of that output's logical bounds, the same primitive windows use. That is the only clip a window card is subject to: previews step along the output's workspace axis and a strip pushes its cards past the preview across that axis on purpose, so cards, border rings, and workspace backgrounds are contained by that one output clip and none of them trims its own geometry. A pad card is the exception: pad cards and the pad backdrop share `Overview::OutputState::pad.tree`, clipped once to the preview they belong to, so no part of the pad reaches the gap beside its workspace. The dragged card is reparented out to the unclipped overview root so it can span outputs, exactly as a dragged window does.

Each workspace has a rounded background behind its cards. The configured alpha controls whether this is a light tint, a translucent panel, or an opaque fill.

With `overview.workspace_wallpaper`, one passive scene buffer per preview and per mirrored surface draws over that fill. The source is the output's background- and bottom-layer trees, walked in place so the copies keep their render order, and each surface's output-local box maps through the same preview origin and zoom the cards use. Every preview clips its own mirrors, so a partially anchored surface cannot reach into the gap between previews.

The real bottom layer is disabled for as long as the overview is open, exactly as the window trees are: a bottom-layer surface appears once per workspace instead of twice at two scales, and at zoom 1 the previews reproduce the output pixel for pixel, so neither the opening nor the teardown swap is visible. Those copies are then the only place their surfaces are sampled, so each one carries the presentation feedback, release points, and frame callbacks that pace its client. The background layer stays enabled: it is the blur source and what shows around the filmstrip. An output where no client maps either layer shows the flat fill.

Each copy carries its surface's opaque region scaled to the preview and rounded inward, because a scene buffer's region is in destination coordinates. Behind an opaque wallpaper copy the scene then skips the background layer, the tint, and the wallpaper blur, which during the zoom would otherwise be drawn under every row.

A dedicated scene root between the layer-shell background and bottom layers carries each output's wallpaper blur node. This placement blurs the background layer while bottom-layer surfaces render afterward and remain sharp. The node's alpha and strength fade with zoom progress. When `[appearance.blur] optimized` is enabled, it samples the optimized background buffer. The node is absent when appearance blur or `overview.background_blur` is disabled.

No window holds the seat while the overview is open, so exactly one card can wear `colors.border.focused`: the live target, meaning the focused view of the active workspace on the output under the cursor. That is the window a focus or close action resolves to through `preferredOutput()`, so the strong border also identifies the current output. Every other workspace marks its own focused view with a blend of `colors.border.focused` into `colors.border.unfocused`, showing where that workspace would land without claiming focus. An empty current workspace leaves no strong border, which is also when those actions have no target.

The live target is resolved per layout pass. `Overview::handleMotion` repaints when the pointer changes output, which covers both hand motion and the cursor warp an output-changing keybind performs, and `onFocusChanged` covers the rest.

Closing the focused window reassigns focus to its nearest predecessor while the overview stays open, or to the next neighbor when there is no predecessor. The markers move with it.

## Dragging

A dragged card renders at 0.75 opacity (`View::kDragOpacity`). This multiplier combines with the client's own surface alpha rather than replacing it, which keeps the insertion preview visible through the card.

The scrolling layout previews insertion beside the actual column edges. For an overflowing strip, prepend and append previews remain visible at the output edges. The dwindle layout previews the direction of the split before the card is dropped.

## Verification

The relevant checks are:

- [`tests/harness/checks/overview/wheel.sh`](../../tests/harness/checks/overview/wheel.sh) for overview interaction and workspace navigation.
- [`tests/harness/checks/overview/panel_popup_anchor.sh`](../../tests/harness/checks/overview/panel_popup_anchor.sh) for release-driven panel menu anchors, rendered popup positions, and an implicit grab releasing over the inert desktop.
- [`tests/unit/animation.cpp`](../../tests/unit/animation.cpp) for terminal spring motion following the analytic solution without accelerating in either direction at the same refresh rate.
- [`tests/harness/checks/overview/shift_wheel.sh`](../../tests/harness/checks/overview/shift_wheel.sh) for physical-axis wheel navigation, notch factors, binding precedence, and rendered `on_overflow` rests using the incoming neighbor in both directions.
- [`tests/harness/checks/overview/keybind_actions.sh`](../../tests/harness/checks/overview/keybind_actions.sh) for configured directional actions and fallback arrow navigation.
- [`tests/harness/checks/drag/external_drag.sh`](../../tests/harness/checks/drag/external_drag.sh) for client drag ownership during overview activation.
- [`tests/harness/checks/drag/opacity.sh`](../../tests/harness/checks/drag/opacity.sh) for composed drag opacity.
- [`tests/harness/checks/drag/left_hint.sh`](../../tests/harness/checks/drag/left_hint.sh) for the visible prepend target on an overflowing scrolling strip.
- [`tests/harness/checks/overview/refocus.sh`](../../tests/harness/checks/overview/refocus.sh) for adjacent focus reassignment when the focused window closes in the overview.
- [`tests/harness/checks/overview/card_lifecycle.sh`](../../tests/harness/checks/overview/card_lifecycle.sh) for a card dropping its live movement effect, running the configured `windows_out` shader after unmap, and disappearing when the close snapshot settles.
- [`tests/harness/checks/overview/close_workspace_switch.sh`](../../tests/harness/checks/overview/close_workspace_switch.sh) for a workspace switch during the closing zoom sliding on after it lands.
- [`tests/harness/checks/overview/focus_motion.sh`](../../tests/harness/checks/overview/focus_motion.sh) for selected-column focus and reveal beginning during the closing zoom.
- [`tests/harness/checks/overview/focus_marker.sh`](../../tests/harness/checks/overview/focus_marker.sh) for one live marker across two outputs, following both an output-changing keybind and plain pointer motion.
- [`tests/harness/checks/overview/effect_scale.sh`](../../tests/harness/checks/overview/effect_scale.sh) for border details and inner overlays shrinking with the zoom, including animated zoom, rotated fractional output scale, and close snapshots.
- [`tests/harness/checks/overview/horizontal_overflow.sh`](../../tests/harness/checks/overview/horizontal_overflow.sh) for cards extending past the scaled workspace preview on either axis while staying inside the output.
- [`tests/harness/checks/workspace/slide_viewport_clips.sh`](../../tests/harness/checks/workspace/slide_viewport_clips.sh) for a sliding workspace clipping its overhanging content to the viewport it travels with.
- [`tests/harness/checks/output/two_output_containment.sh`](../../tests/harness/checks/output/two_output_containment.sh) for cards staying off a neighbouring output, overview included.
- [`tests/unit/presented_crop.cpp`](../../tests/unit/presented_crop.cpp) for the presented-crop math shared with window presentation.
