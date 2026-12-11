# Render performance

Every output frame resolves to one of two costs: a page flip of the client's own buffer, or a GLES composite into Umbriel's output buffer. Which one happens decides how much GPU time a fullscreen client is left with, so it is the first thing to establish when a frame rate is lower than expected.

## Scanout eligibility

`scene_entry_try_direct_scanout` ([`wlr_scene.c:2917`](../../umbrielfx/types/scene/wlr_scene.c)) is attempted only when the render list holds exactly one entry, no color transform applies, no gamma LUT upload is pending, SDR capture is off, and damage highlighting is off (`:3574-3577`).

The fork adds four conditions upstream does not have:

- A transient animation slot anywhere in the scene vetoes scanout. The same predicate also disables visibility and opaque culling and forces whole-output damage. It is scene-global, not per output and not per subtree, so one animating node changes the cost of every frame on every output until it settles. A bounded slot is exempt: a transient slot whose program is shape-preserving, such as the built-in open and close fade, damages only its node's bounds, keeps culling outside its subtree, and vetoes scanout only on outputs whose render list holds part of that subtree.
- A persistent effect visible on the output vetoes scanout there (`:2924`). `render_data.persistent_visible` (`:3242-3260`) is set when a render-list entry sits under a node carrying a window, overlay, or border-effect slot, or when the output has a screen or cursor effect. Other outputs keep scanout; [Effects](effects.md#state-scanout-damage-and-culling) has the damage and culling rules.
- A node's `visible` region must equal its full rect (`:2933-2946`), because scanout bypasses `node->visible`. An ancestor tree clip therefore forces composition even when nothing overlaps the node.
- A non-neutral HDR white-point adjustment on a PQ output vetoes direct scanout. It also requires software cursors so the whole displayed image receives the same transform. Restoring neutral white or returning to SDR releases this constraint. The adjustment is folded into the existing output matrix before PQ encoding, without an extra render pass. See [HDR white-point adjustment](client-buffer-constraints.md#hdr-white-point-adjustment).

Umbriel holds `wlr_output_lock_attach_render` while an output animates ([`output.cpp:1343-1346`](../../src/output/output.cpp)) and vetoes tearing for the same frames (`:1385-1387`). Persistent effects trigger neither.

`direct_scanout = false` on an output, or `WLR_SCENE_DISABLE_DIRECT_SCANOUT=1` process-wide, forces composition. Both are documented in the [output guide](../user/outputs.md#direct-scanout) and exist for drivers that mispresent scanned-out buffers.

## Output background clearing

The scene background follows `colors.backdrop`, including its alpha. At the start of composition, the background draw replaces uncovered damaged pixels with `WLR_RENDER_BLEND_MODE_NONE`. It must not blend with the previous frame in a reused swapchain buffer: transparent black would leave old window pixels intact, and a translucent background would retain faded remnants. Ordinary scene nodes still blend over this initialized background, and opaque culling still excludes regions that those nodes will overwrite.

The `effects-background-clear` regression moves an opaque rectangle, checks that its framebuffer is reused, and verifies that its old location becomes the configured background, including alpha. It covers transparent, translucent, and opaque backgrounds.

## What puts a second entry in the render list

Occlusion culling drops nodes beneath a fully opaque one, so a fullscreen client whose buffer is opaque normally leaves a single entry. Opacity comes from the buffer's format or from the client's declared opaque region (`wlr_scene.c:428-435`). What survives culling in practice:

- A per-surface blur node, created whenever the surface does not declare an opaque region covering its content box ([`surface_blur.cpp:63-67`](../../src/scene/surface_blur.cpp)). `surfaceTransparent` at `:39-44` consults only `wlr_surface::opaque_region`, so a client presenting an alpha-channel format without declaring one gets a blur node even though it never blends.
- A backdrop rect whose color does not match the scene background. The skip (`wlr_scene.c:2769-2778`) compares against `wlr_scene_set_background_color`, which the output clear also paints, so a matching rect renders nothing the clear would not. Measured on a headless output with one fullscreen client: 7 entries with `#000000FF` and 7 with `#26233aFF`, where before the clear took the configured color it was 7 and 8.
- A backdrop rect of any color, on a fractionally scaled output, once anything is above it. The skip additionally requires `render_list->size == 0`, and the list is built top down, so "empty" means nothing is drawn over this rect. A fullscreen window is, so the skip cannot fire. That condition is upstream wlroots, added in `e34cc235`: fractional scaling expands the repaint region in `scale_output_damage()`, so a neighboring node can leak a pixel into the area a skipped rect would have covered (`swaywm/sway#8233`). Relaxing it reintroduces that leak. Confirmed on `3840x2160` at scale `1.25` with a black backdrop: `2 render list entries: 1 buffer, 1 rect`.
- Any visible layer-shell surface on the output.
- The overview, the session lock, the configuration banner, the cheatsheet, and the quit confirmation.

Occlusion makes every backdrop condition above moot. A fullscreen client whose buffer the scene sees as opaque empties the rect's `visible` region, and it is dropped at `:4596-4599` regardless of color, scale, or the fractional guard. So backdrop rects only ever cost a client that presents an alpha-channel format without declaring an opaque region. `vkmark` is such a client, which is worth knowing before using it to investigate this.

Fractional scale does not by itself change the buffer size. A client that implements `wp_fractional_scale_v1` and viewporter presents at the full mode size and sets a logical destination, so no plane scaling is involved. A client that ignores the protocol presents at the logical size, and then `scene_entry_try_direct_scanout` stages a `buffer_dst_box` larger than the buffer and asks the backend to accept primary-plane scaling (`wlr_scene.c:3022-3048`). Rejecting every buffer whose size differs from the output pixel size would also exclude this case, but Umbriel keys eligibility on render-list cardinality, so the background node is what must be skipped.

## Background blur invalidation

Each output observes visual changes in its background scene subtree through an UmbrielFX addon. Node changes and nonempty buffer damage invalidate the shared optimized blur cache, including desynchronized subsurface updates, child placement, layer geometry, fades, and color changes. Buffer damage is observed before visibility culling because content hidden behind a window can still be visible through that window's cached blur. Invalidation also schedules a frame when the source itself has no visible damage.

Frame callback requests with no visual changes leave the cache valid. Multiple changes before the next cache rebuild share one invalidation. The cache node lives outside the observed subtree, so rebuilding it cannot invalidate itself. Output and backdrop configuration changes retain their explicit invalidation.

`render/optimized_blur_idle` checks that a background client receives a batch of callbacks without producing captured pixel damage, then verifies new parent and child pixels, child placement, and layer geometry through a blurred window. `render/optimized_blur_layer_exit` covers animated map and unmap transitions.

## Blur transparency masks

A blur node with `ignore_alpha` writes its window's opaque pixels into the target's stencil and composites the blur only where the stencil is set. The stencil is cleared with a scissor limited to the bounding box of the composite's clip, the pixels that composite tests, and is not cleared again afterwards. Clearing the whole target cost two full-target stencil writes per blur node in every frame, whatever the damage: in a headless 5120x2160 hover frame they took about 130 of the 312 microseconds of GPU time spent before submission. Every mask clears the pixels it tests before it writes them, so stencil values another mask left elsewhere, earlier in the frame or in a previous one, are never read.

`effects-blur-mask-damage` repaints a hover-sized change that opens a hole in a masked window and compares the damaged frame with a full repaint, with a live blur and with the optimized cache. It then stacks two masked windows in one frame, with a hole on the upper window's edge over the lower window's mask, and checks that the hole matches a frame without the upper blur. Skipping the clear, clearing vertically flipped rows, or clearing one pixel short of the bounds each fails it.

## Kept live blur levels

A live blur samples the composition beneath it, so before this every damage that reached a live blur node blurred its backdrop again, including damage from the translucent surface drawn above it. A notification that commits on every frame blurred its whole backdrop on every frame although nothing beneath it changed.

Each output now keeps the half-resolution level that the fused live blur composites from, in one buffer shared by all live blur nodes on that output, and remembers per node which output pixels it may composite from it. Damage invalidates a node's kept pixels within the blur's sample size of the damage unless the damaged node is the blur itself or is drawn above it. Restacking is checked at render time instead: the kept pixels carry a key of the render-list entries drawn beneath the node within its reach, and a different key drops them. A frame whose damage reaches only kept pixels composites the kept level and redraws the damaged reach of the node without blurring and without the padding ring. Geometry, scale, transform, blur passes or radius changes, full-output damage, effect frames, captures and debug damage drop the kept pixels. Opaque content above a node within its reach also drops them, since it culls the backdrop the blur would sample. A node beneath keeps its level texels when two nodes' reaches overlap; the node above keeps no pixel that reads them.

Storing the level costs a copy. When the backdrop changes on every frame, for example a window redrawing beneath a notification, the node blurs again before any frame composites what it stored. After two such stores in a row the node stores only on every ninth blurring draw, until a store is composited again. In a headless 5120x2160 frame with a full-window redraw beneath a notification and a bar, the copies otherwise added about 100 microseconds of GPU time to every frame.

The level costs one buffer per output, half the output size in each direction in the composition format: about 22 MB at 5120x2160 with FP16, about 11 MB with 8-bit channels. It ages like the scratch working set below rather than with a budget of its own: a frame that stores into it or composites from it holds it like a lease; otherwise it is freed after 600 idle rendered frames and is never evicted for the idle scratch budget, so a pause in the live blur does not reallocate it. Freeing it starts a new level generation, so the next frame blurs again. At most 16 live blur nodes per output keep pixels; further nodes blur as before.

`effects-live-blur-cache` steps a scene with kept levels and the same scene without them in lockstep, three frames per step so every swapchain buffer sees each change, in sRGB and through a linear color transform, with one live blur and with a second live blur overlapping it, on outputs at scale 1, 4/3 and 2 and rotated by 90, 270 and flipped by 180 degrees. Every frame must match the scene without kept levels to one step per channel. The blur noise is off there: it hashes the interpolated texture coordinate, whose last bits move with the shape of the redrawn rectangles, so a fresh partial repaint and a full repaint already differ by up to the noise amount, and bilinear weights round by one step the same way. It covers commits of the surface above the blur, changes out of and within reach, a partial window commit beneath it, a change beneath it on every frame followed by surface commits, moving the blur's layer, moving the blur within its layer, resizing it, an opaque rect above within reach, and raising and lowering a rect across the blur. Dropping the damage invalidation, treating any damage source as drawn above, ignoring the key of the entries beneath, keeping levels under opaque content above, reusing under opaque content above, skipping the reach in the damage, a texel margin one too small, keeping padding pixels, letting a node above take a lower node's texels, or resuming stores too late after the backdrop holds still each fails it.

## Retained scratch

Transient scratch buffers are reused for eight idle rendered frames, avoiding allocation churn when a 30 Hz background update arrives between 144 Hz animation frames. The buffers leased by the last frame that leased any scratch form the working set, and those of the frame that leased the most bytes since the previous such set retired form the peak set. Both stay for 600 idle rendered frames, so an effect that pauses for longer, such as blur redrawn on only some frames while the pointer moves or another effect's smaller buffers in between, reuses its whole chain instead of allocating it again. Only frames that end through the pool count: a still output, or a frame presented again without composing, keeps the sets. Other buffers kept beyond the original two-frame grace period share a 32 MiB budget per output; the oldest idle entries are evicted first. Active leases and both sets are excluded from that cap. The kept live blur level ages like the working set. Persistent blur-cache eviction is unchanged.

`perf-budget-scratch-pool-eviction` covers reuse, idle-memory limits, live-lease protection and eventual retirement; `perf-budget-scratch-large-working-set` covers a large chain across pauses longer than eight frames, and `perf-budget-scratch-alternating-users` one across runs of frames that lease only another effect's smaller buffer. `perf-budget-live-blur-level-budget` checks that an idle kept level is not evicted for the budget while idle scratch outside the working and peak sets is, that a level used in every frame is kept, and that an unused level outlives the eight-frame scratch limit and retires after the working set limit.

## Surface opacity

Each window's content tree owns its compositor opacity multiplier in a node addon. A scene surface resolves the closest multiplier on itself or its ancestors and combines it with committed client alpha before the guarded buffer setter runs. Unchanged commits, clip changes, and scale changes therefore preserve rule, fade, drag, and focus opacity without resetting to client alpha and damaging the same pixels again.

New subsurfaces and popups inherit opacity when their scene surfaces are created or reconfigured. An unchanged commit only resolves the committing surface's ancestry; it never refreshes the whole window. Changing the tree's multiplier refreshes existing descendant surfaces, including disabled nodes, and reparenting refreshes inherited opacity against the new ancestry. An explicit `1.0` multiplier overrides any outer multiplier. Plain snapshot buffers keep their directly assigned opacity.

The separate window-capture scene has no desktop opacity marker, so its surfaces use client alpha without baking in the desktop multiplier.

`render/color_damage` verifies callback delivery without captured damage at opacity `1.0` and `0.95` for PQ and sRGB content, including synchronized and desynchronized subsurfaces. Title-based window rules change opacity in both directions and must each produce one changed frame without a config reload. `render/window_capture_color` also checks the first frame from a late subsurface, a rule change during same-surface remapping, and independent window capture pixels throughout those transitions.

## Per-frame work outside the render pass

UmbrielFX counts live fractional presentation transforms process-wide. With a zero count, visibility updates, hit tests, and draws use the identity map without walking ancestors.

### Internal framebuffer texture views

Renderer-owned offscreen buffers with texture-renderable formats bind their EGLImage to one texture when storage is allocated and attach that same texture to their rendering framebuffer. Later passes sample the texture that received the rendering commands, avoiding separate renderbuffer and texture siblings of the EGLImage. The texture and its binding live until the storage is destroyed, so the output color-transform pass does not call `glEGLImageTargetTexture2DOES` again. Replacing the buffer after a size or format change creates a new texture binding. Stencil storage attaches independently. Client-produced 2D DMA-BUFs retain their renderbuffer attachment and refresh their texture view on each import.

When scene blur is enabled and blur needs to sample the current composition, SDR composition uses an output-owned, texture-backed target shared across swapchain buffers. Blur samples the current composition through that texture instead of reimporting the output's renderbuffer image. Pixels retain their normal SDR encoding and alpha blending, and submission copies the updated region to the output unchanged, including RGB where alpha is zero, so a frame looks the same whether it composed offscreen or directly.

The scene selects the target before the pass begins. It is used when:

- An optimized-blur node is dirty and rebuilds its cache.
- Blur samples live pixels, it doesn't read the cache, the cache is missing or doesn't match the output buffer's size and format, or the node sits under a drag animation, whose capture can lie off the output.
- A capture-exclusion pass has a blur node the exclusion policy keeps. That pass draws its own node list, which can include blur the display list hides, and its blur never reads the cache.
- The render list holds any blur or optimized-blur node, even a clean marker with no visible blur, and either the target can't be replaced by the cache or something else reads the composition.

An output format other than 8-bit 8888 keeps composing offscreen. A direct frame would blend at the output's precision, and clamp values above 1.0 that an FP16 target keeps until later layers blend, while the shared target uses 8-bit precision without FP16 support. Mixing the two would make identical layers differ by cache state, and partial damage could leave both in one frame. A linear color transform composes offscreen. Active scene effects and capture saves copy the current target, and would reimport the output image if rendered directly.

Frames whose blur only reads a clean cache render directly, including at reduced strength, and skip the blur padding save, which would otherwise sample the output image. Outputs without blur render directly unless an output color transform requires linear composition.

The SDR target uses ABGR8888, or ABGR16161616F for opaque XR30 and XB30 outputs when FP16 rendering and linear filtering are supported. A new, resized, reformatted, or invalidated target requires whole-output damage before incremental updates can preserve untouched pixels. Failed submission invalidates the target. Direct rendering or scanout invalidates both shared composition targets, and switching between encoded SDR and linear composition invalidates the other target. Effect-buffer cleanup releases the SDR target. It remains separate from the linear FP16 blend buffer and the generation-matched HDR-to-SDR capture sidecar described in [HDR capture view](client-buffer-constraints.md#hdr-capture-view).

Opaque 10-bit XR30 and XB30 buffers use renderbuffer attachments because their RGB10 texture views are not color-renderable in GLES. This includes the SDR sidecar used to capture an HDR output. Their sampling textures refresh the EGLImage view on import so later captures observe the current frame. `hdr-sdr-capture` checks real GPU rendering and 8-bit pixel readback across successive frames for 8-bit, XR30, and XB30 targets, including reuse of the output-local sidecar.

`color-framebuffer-texture-binding` checks the actual color attachment, counts real EGLImage attachments, and samples pixels across full and partial FP16 updates, stencil attachment, storage replacement, and repeated client-buffer imports. A partial update must change the painted region and preserve its neighbor without another EGLImage attachment. Restoring the internal renderbuffer path must fail the texture-attachment check; restoring repeated texture reattachment must fail the owned-buffer reuse check.

`color-sdr-composition-selection` renders a scene through the output pass and checks which frames use the shared SDR target: a dirty cache rebuild, live blur with a clean cache, and an invalid cache use it, while a clean cache renders directly. A partial-damage frame at reduced strength checks that cache-only blur adds no padding to the damage and preserves untouched pixels.

`color-sdr-composition-10bit-selection` repeats the selection on an opaque 10-bit output, with or without FP16 support, and checks that a clean cache and a marker-only frame keep composing offscreen. It skips when the output has no such format.

`color-sdr-composition-alpha-copy` seeds the shared SDR target with nonzero RGB at zero alpha and checks that submission preserves all four channels in the output buffer. This isolates the copy from cache selection and from the scene API's premultiplied color requirements.

### Gamma capability queries

Scene construction queries hardware gamma capability only when a gamma transform exists and the renderer supports output color transforms. Frames without a gamma transform skip this synchronous backend lookup. On atomic DRM, the lookup reads properties while acquiring the device's modeset locks. Active gamma transforms retain the capability check on each build, so the result follows the current output state. Removing a shader gamma transform still damages the whole output and rebuilds the combined color transform.

This reduces unnecessary DRM work, but did not resolve the reported DDC-triggered lag on the affected hardware.

### Batched scene updates

Every scene setter that changes a node recomputes visibility and output membership for every node under the changed area, then damages the outputs. An overview frame changes dozens of nodes per card. `umbrielfx_scene_begin_update_batch` and `umbrielfx_scene_end_update_batch` defer that work: inside a batch a change only records its old visible region and new bounds, and the outermost end walks the union once and damages the old regions plus what is visible in it now. The overview wraps each layout pass and each card relayout after a client commit in a batch. Visibility, output membership, and damage are stale inside one, so nothing may build an output's state until it ends; `scene_output_build_state` asserts this. `perf-budget-update-batch` checks that a batch ends with the visibility separate updates reach and damages at least what they damage.

Setting a scene buffer's buffer drops its uploaded texture, even for the same buffer. Title and tab bar labels therefore keep a lock on the label buffer they show and set it only when it changes, so a redraw during a resize or an overview animation uploads only labels that changed. Overview card captions are re-rendered on a width change only when the title is cut at the old or the new width.

### Hardware-cursor capture pacing

**Invariant:** a plane-cursor transition on an output whose capture source carries a live cursor-metadata session must deliver a frame, even when nothing else damaged the output. A cursor that is already hidden and merely moves presents nothing and therefore lands no damage.

With `hardware_cursor = true` the cursor is KMS state, so a cursor-only move produces no scene damage. Capture consumers are fed from commits, so an idle output would record a frozen cursor.

`Output::paceCursorPlaneTransition` diffs a plane sample (visibility, enabled state, position, dimensions, hotspot, buffer identity) and on change damages both the old and the new box. The old box is the load-bearing part: a leave must come from the *previous* sample, because wlroots has already marked the cursor invisible by the time the move is observed. A transition that changes what the cursor presents lands at least one box. A hidden cursor in motion lands none, since nothing visible changed. The damage itself schedules the commit a cursor-metadata client is blocked on.

**Gate:** `Server::hasCopyCaptureFor`, keyed on the source output: a live cursor session attaches its update listener to the cursor of the source it was created for, and the gate reads that attachment for this output's sources only. One client recording output A with cursor metadata never paces its pixel-only capture of output B. Screencopy never registers; pixel-only sessions register but no cursor session is attached to their source. Software cursors drop the plane entirely.

**Trigger:** once per frame, in `Output::handleFrame` (`output.cpp:1415`), before the `wlr_scene_output_needs_frame` test, so the frame already running commits the damage. wlroots clears `needs_frame` on commit, so every plane mutation since the last commit is diffed exactly once; the umbrielfx scene's own `needs_frame` listener is what scheduled that frame. Sampling at frame time keeps position and cursor-buffer identity consistent, since wlroots raises the signal inside `wlr_cursor_move` before it swaps `cursor_front_buffer`. Checked by `render/capture_pacing` (move, crossings both directions, hide, image, hotspot, size, and pixel-only idle held by the same client that holds the cursor session on the other output) through the synthetic `plane-cursor` command, since the harness has no DRM plane, plus `tests/unit/cursor_plane_pace.cpp` for the transition decisions. Real-plane behaviour needs a native session.

`Output::handleFrame` runs `flushDirty` and `Server::tickAnimations` before any damage test. Surface commits preserve compositor opacity directly, so no per-frame opacity repair walk is needed. `ColorManager::updatePreferredDescriptions` compares cached output descriptions and surface preferences so output membership and reference-white changes reach clients. Scene surfaces resolve their committed native or Wine color state during surface reconfiguration, before applying guarded scene setters. An unchanged description therefore produces no reset and restore damage. Snapshot and overview copy paths apply each surface's committed description directly.

`wlr_scene_output_send_frame_done` at the end of that function is unconditional and must stay so (`output.cpp:1557`). Mailbox and FIFO clients block on `wl_surface.frame`, so skipping it on the nothing-to-render path stalls them permanently.

## Renderer loss recovery

UmbrielFX checks `glGetGraphicsResetStatusKHR` when a buffer render pass begins. A reset emits the renderer's `lost` signal, but the listener only queues a one-shot event-loop idle callback. Recovery cannot destroy the renderer from the listener itself: `wl_signal_emit_mutable` still owns temporary listeners in that signal, and the failed render call still has the renderer on its stack. Loss notifications observed before the idle callback runs are coalesced into that one recovery.

Once the lost-signal callback and active render call have unwound, the idle callback creates a renderer and allocator, moves the lost listener, rebinds the compositor and every output, schedules fresh frames, then destroys the old objects. Shutdown cancels a pending recovery, and a failure to queue or construct the replacement terminates the compositor without attempting synchronous teardown.

[`render/renderer_recovery.sh`](../../tests/harness/checks/render/renderer_recovery.sh) emits two lost notifications in one dispatch and requires exactly one completed replacement followed by a drawn frame. The headless check covers signal lifetime, coalescing, and renderer rebinding. It does not exercise a hardware or driver reset, so reset detection and recovery on a physical GPU still require a running-session check.

## Zones

A `tracy` build carries CPU zones at those boundaries through [`src/core/tracy.h`](../../src/core/tracy.h): `Output::handleFrame`, `Output::flushDirty`, `Output::render` (split into `Output::buildState` and `Output::commitState`), `Server::tickAnimations`, and the overview's setup: `Overview::open`, `Overview::beginPresentation`, `Overview::buildState`, and `Overview::layoutOutput`. umbrielfx carries paired CPU and GPU zones across its render pass. Every `wlr_scene_output_build_state` exit emits a frame mark, including the scanout one, so a capture separates scanned-out frames from composited ones: a scanned-out frame has a frame mark and no render-pass zones. Build and capture instructions are in [CONTRIBUTING.md](../../CONTRIBUTING.md#profiling).

Two plots per output come from `Output::handlePresent` and show whether frames reached the screen: `<output> present interval ms`, the time between presented frames, and `<output> vblanks per present`, the vblank counter's step between them. While frames keep coming, a step above 1 is a missed vblank. The vblank plot is absent on backends without a vblank counter, such as headless.

The GPU zone `fx_render_pass` spans a whole render pass, from `fx_begin_buffer_pass` to the last command `render_pass_submit` issues, so its length is the pass's GPU time. Both GPU zones end before the flush or fence that submits the pass.

umbrielfx adds these zones for effect costs:

| Zone                                    | Where                                                                                              | Fires                                                                                                                                  | Text                                                                                                     |
| --------------------------------------- | -------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------- |
| `render list`                           | `wlr_scene_output_build_state`, [`wlr_scene.c:3436-3441`](../../umbrielfx/types/scene/wlr_scene.c) | Every render-list build, including the scanout ones                                                                                    | Output name and render-list length, such as `HEADLESS-2 4`, formatted only while a profiler is connected |
| `fx_render_pass_init_offscreen_buffers` | `:5582-5591`                                                                                       | Only when the output initializes offscreen buffers: blur, a transient slot, or `persistent_visible`                                    | Output name                                                                                              |
| `scene_node_bounds`                     | `scene_node_update`, `:1524-1526`                                                                  | Every enabled-path node update                                                                                                         |                                                                                                          |
| `scene_node_drawn_expand`               | `:1457-1463`                                                                                       | The expand walk, over ancestors and descendants, on every node update while the scene has effect state, including the disabled path    |                                                                                                          |
| `draw_animation_texture` (CPU and GPU)  | [`fx_pass.c:691`](../../umbrielfx/render/fx_renderer/fx_pass.c)                                    | Every effect program draw: animation slots, border, window, screen, and cursor effects, border light, and the shadow of a slot program |                                                                                                          |

`tracy-csvexport -u` prints each CPU zone event with its text in the `value` column, and `-g` prints each GPU zone event. Zone text is formatted only while a profiler is connected, so a disconnected `tracy` build pays no formatting per draw. A render-pass zone that ends on a failure path carries a `Fail On Line` text; a successful one carries only the labels its draw adds.

## Workloads

An uncapped client's frame rate on Wayland is bounded by how fast the compositor releases superseded buffers, not by how fast it presents. A client in immediate or mailbox mode reaches tens of thousands of frames per second while the output still presents at its refresh rate, so almost every frame it counts was discarded. Measured on a 165 Hz output, a 7800 XT, and a visible window:

```
vkmark -s 1920x1080                            shading  60775 FPS   0.016 ms
vkmark -s 1920x1080 -b effect2d:kernel=blur    effect2d 16106 FPS   0.062 ms
vkmark -s 1280x720  --present-mode fifo        shading    165 FPS   6.061 ms
```

So pick the workload for the question:

| Question                                        | Workload                                       | Reading                                                                                                                                                                                                                                                                                                                                                                 |
| ----------------------------------------------- | ---------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Did the commit and buffer-release path regress? | `vkmark --fullscreen --present-mode immediate` | The absolute number, which is per-commit compositor CPU cost and nothing else. Very sensitive, and unrelated to composite cost.                                                                                                                                                                                                                                         |
| Is presentation smooth?                         | `vkmark --fullscreen --present-mode fifo`      | Frametime, not FPS. FPS pins to the refresh rate whenever nothing is missed, so only the frametime spread and the missed-frame count carry information. This is the stutter instrument.                                                                                                                                                                                 |
| Does the XWayland path cost anything?           | Not answerable this way                        | An X11 client's frame counter measures its swaps to Xwayland, which Xwayland absorbs independently of Umbriel's buffer release, so the number is not comparable to a native client's. Measured at an identical `1280x720` surface: `glmark2-es2-wayland` scored 50140 and `glmark2-es2` scored 65347. The X11 path is not 30% faster; it is measuring a different loop. |
| Why is a game slower here than elsewhere?       | The game                                       | Nothing lighter is GPU-bound enough for the compositor's GPU share to show up in the client's own frame rate. Read the compositor's cost from its zones instead, and the client's from an external overlay.                                                                                                                                                             |

`vkcube` prints no frame rate at all, and its `--c <framecount>` exits after that many submissions rather than that many presentations, so timing it measures nothing useful.

Run each with the panel hidden and again with it visible. That pair is the cheapest test of whether the render list still holds one entry.

### Headless measurements

Measured 2026-09-26 on a laptop with an Intel Arc (ARL) iGPU and an NVIDIA RTX 5060 Laptop GPU, in a `tracy` build. Each instance runs headless with two 1280x720 outputs at 60 Hz, the renderer pinned to the Intel render node, and `vkmark` 2025.01 on the same device:

```sh
WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=2 WLR_RENDER_DRM_DEVICE=/dev/dri/renderD129 \
  build-tracy/umbriel -c config.toml
vkmark -D <intel-uuid> --present-mode immediate -b shading:duration=5
```

Render node numbers follow probe order; `/sys/class/drm/renderD*/device/driver` names the driver behind each. `tracy-capture` and `tracy-csvexport` come from `nix shell nixpkgs#tracy`. The client library is built from the Tracy tag matching that package's version (`nix eval --raw nixpkgs#tracy.version` prints `0.13.1`), with the [CONTRIBUTING.md](../../CONTRIBUTING.md#profiling) commands. `just tracy` needs `AR=gcc-ar` at configure time when `AR` names an `ar` without the LTO plugin, as the development shell's `AR=ar` does. Frame rates are taken with the profiler disconnected, three runs each. Zone numbers are medians over 2 to 4 second captures. The headless backend never scans out, so scanout state and refresh-locked `fifo` numbers are not measured here (they need a TTY session with two physical outputs).

Composition per effect kind, a tiled 800x600 `vkmark` in `immediate` mode with the pointer moved over it by `pointer-client 2560 720 move 640 360`, and the bundled presets under `examples/effects`:

| Effects                                               | `vkmark` FPS     | `Output::render` CPU | Program draws per frame | GPU per draw |
| ----------------------------------------------------- | ---------------- | -------------------- | ----------------------- | ------------ |
| None                                                  | 7164, 7151, 7094 | 120-130 µs           |                         |              |
| `border = "pulse"`                                    | 6203, 6292, 6264 | 275 µs               | 5                       | 70 µs        |
| `window = "scanlines"`                                | 6498, 6585, 6577 | 243 µs               | 4                       | 44 µs        |
| `screen = "vignette"`                                 | 6919, 6967, 6852 | 156 µs               | 1                       | 62 µs        |
| `cursor = "glow"`                                     | 7157, 7122, 7152 | 122 µs               | 1                       | 12 µs        |
| All four, plus `reveal` and `squash`                  | 5944, 5996, 5914 | 305 µs               | 9                       | 61 µs        |
| `reveal` on four opening 600x400 windows, no `vkmark` |                  | 99 µs                |                         | 65 µs        |

The no-effect `Output::render` range spans three captures. GPU times are `draw_animation_texture` GPU zones. They exclude the border light's pyramid and its blur passes, which carry no zone of their own.

A physics drag of a large window, on one 3840x2160 output: `unmap-client big 3000 1700`, floated by a window rule, is dragged by `pointer-client` holding Super and the left button through 60 moves of 260 px with 40 ms pauses, with blur off, shadows on, and the clock running:

| `[animation.windows_drag] physics` | Frames in 2 s | `Output::render` CPU | Program draws per frame | GPU per draw       |
| ---------------------------------- | ------------- | -------------------- | ----------------------- | ------------------ |
| `true`                             | 126           | 203 µs               | 4                       | 2.5 ms (2 to 4 ms) |
| `false`                            | 127           | 85 µs                | 0                       |                    |

The deformation program and the shadow it re-captures run through `draw_animation_texture`, so their GPU cost is that zone's: about 10 ms per frame on this iGPU at 4K, inside the 16.7 ms budget, so the output keeps its 60 Hz.

## Persistent-effect isolation

A persistent border or window effect costs only the outputs where its result is visible. Four runs check that, each path separately, with two outputs: A carries the effect and B a workload that stays the same. Transient animations are off (`[animation] enabled = false`), blur is off, and the effect is toggled by editing the configuration and running `umbriel msg config-reload`.

- **Scanout.** The scan-out messages are wlroots debug output, so this run starts the compositor with `UMBRIEL_WLR_DEBUG=1`. A shows an ordinary desktop with several visible windows, so it never scans out. B runs an eligible fullscreen client, such as `vkmark --fullscreen --present-mode fifo`, whose `render list` zone reads `1`, and `~/.cache/umbriel/umbriel.log` shows `Direct scan-out enabled`. Toggling A's effect at least three times must add no `Direct scan-out disabled` after that line. The log rotates at 1 MiB and keeps one previous file, so the check reads both, oldest first: `cat umbriel.log.1 umbriel.log 2>/dev/null | sed -n '/Direct scan-out enabled/,$p' | grep -c 'Direct scan-out disabled'` prints `0`. The log names no output (`wlr_scene.c:3618`), so A's fixed ineligibility is what attributes the lines to B. Highlight mode cannot serve this run: scanout requires damage highlighting off (`:3574-3577`), so every output composites while it is on.
- **Damage.** With `WLR_SCENE_DEBUG_DAMAGE=highlight`, B shows a small continuous update. Screenshots of B with A's effect off, on, and within 50 ms of each toggle must show highlight only inside that update.
- **Culling.** B holds a tiled `vkmark` and a floating window over it, so it composites every frame with occluded content. The `render list` zone's length for B must not change across toggles, and A's may change only by the effect's own entries.
- **Offscreen buffers.** The `fx_render_pass_init_offscreen_buffers` zone must never fire for B while A toggles, and must fire for A only while the effect is on.

The same runs repeat with a window effect, then with the window moved across the boundary, the effect removed, and a border light with `spread = 128` next to the boundary.

Results, measured 2026-09-26 with the headless setup above. B is `HEADLESS-2` (layout x 0 to 1280) and A is `HEADLESS-1` (1280 to 2560). The scenes come from the harness clients and `vkmark`:

- B: `vkmark --present-mode immediate`, tiled at 800x600, and `unmap-client b-overlay 200 150`, floated by a window rule.
- A, after `umbriel msg output-focus-right`: `unmap-client a-other 400 300` and `unmap-client a-win 400 300`, tiled, with `a-win` focused and carrying the effect, and the pointer moved over it with `pointer-client`.
- Damage run: B holds `foot` running `sh -c 'i=0; while :; do printf "\r%05d" $i; i=$((i+1)); sleep 0.05; done'` in place of `vkmark` and the overlay.

| Run               | Effect on A                                                                              | Metric                                                                | Result                                                                                                                                                                                                                                                               |
| ----------------- | ---------------------------------------------------------------------------------------- | --------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Scanout           | `border = "pulse"`                                                                       | `Direct scan-out disabled` on B after `enabled`                       | Not measured here (needs a TTY session with two physical outputs). The headless backend never scans out.                                                                                                                                                             |
| Damage            | `border = "pulse"`                                                                       | B's highlight bounds over nine screenshots                            | 35x13 at 290,10 in all nine: the counter's cells. A shows highlight over the effect's 662x441 drawn bounds while it is on.                                                                                                                                           |
| Damage            | `window_effect = "scanlines"`                                                            | B's highlight bounds over nine screenshots                            | 35x13 at 290,10 in all nine. The program reads no time, so A shows no highlight once it is drawn.                                                                                                                                                                    |
| Culling           | `border = "pulse"`                                                                       | `render list` length over three toggles                               | B: 6 in all 376 frames. A: 6 with the effect off, 7 with it on. The extra entry is the border light's: the same preset without `[light]` keeps A at 6.                                                                                                               |
| Culling           | `window_effect = "scanlines"`                                                            | `render list` length over three toggles                               | B: 6 in all 376 frames. A: 6 with the effect off and on.                                                                                                                                                                                                             |
| Offscreen buffers | `border = "pulse"`                                                                       | Zone events per output over three toggles                             | B: 0 of 376 frames. A: 201 of 376, the frames with the effect on.                                                                                                                                                                                                    |
| Offscreen buffers | `window_effect = "scanlines"`                                                            | Zone events per output over three toggles                             | B: 0 of 376 frames. A: 143 of 319.                                                                                                                                                                                                                                   |
| Boundary move     | `window_effect = "scanlines"` on a floating 400x300 window                               | Zone events per output, 2 s at each position                          | On A: A 128 of 128, B 0 of 127. Dropped across the boundary at x 1120 to 1520: B 128 of 128, A draws nothing (0 entries), because a dragged window joins the output under the pointer and draws only there. Moved onto B: B 126 of 126, and A has no lit pixel left. |
| Effect removal    | `window_effect` reloaded to `"off"` with the window on B                                 | Zone events on B; the window's pixels                                 | B 0 of 128. The window's mean color is its fill, `85 119 170`.                                                                                                                                                                                                       |
| Light             | `border = "pulse128"`: `pulse` with `light.spread = 128`, window 40 px from the boundary | Zone events per output; B's render list; B's pixels in x 1100 to 1280 | A 128 of 128, B 0 of 129. B's render list gains one entry (7 against 6), and B draws the light's tail: 11796 pixels in that strip at 1 to 2 of 255.                                                                                                                  |
| Light moved away  | Window dragged 700 px right                                                              | The same                                                              | B 0 of 127, render list 6, and no lit pixels left in the strip.                                                                                                                                                                                                      |

So an output the light reaches without the ring pays one render-list entry and the light draw, and no offscreen buffers.

While the scene has effect state, `scene_node_update` also runs the expand walk over the node's ancestors and descendants. Its zone against the `scene_node_bounds` zone in the same updates, as calls, median per call, and total per output frame:

| Workload              | Output frames | `scene_node_bounds`       | Expand walk               |
| --------------------- | ------------- | ------------------------- | ------------------------- |
| Border toggles        | 754           | 55 calls, 72 ns, 10 ns    | 56 calls, 41 ns, 5 ns     |
| Window-effect toggles | 697           | 15 calls, 65 ns, 6 ns     | 8 calls, 230 ns, 3 ns     |
| Physics drag at 4K    | 128           | 180 calls, 669 ns, 2.1 µs | 180 calls, 658 ns, 1.3 µs |

The expand walk runs only while the scene has effect state, and also on the disabled path, where the bounds zone does not, so the counts differ. Per output frame it costs less than the bounds walk in all three runs; per call it ranges from about 0.6 times the bounds walk (41 against 72 ns) to 3.5 times it (230 against 65 ns). Each time includes the zone's own begin and end.

## Measurement caveats

- Confirm the surface is presented before trusting any uncapped number. A `fifo` run that does not pin to the output's refresh rate means the surface is not reaching the screen: Umbriel culls invisible nodes outright (`wlr_scene.c:2761`), and a culled surface has its buffers released immediately, which looks like an excellent frame rate.
- A connected profiler reschedules every output frame as soon as the previous one lands (`wlr_scene.c:2453-2456`), so the compositor renders continuously instead of on damage. Zone costs stay comparable; frame rate and idle behavior do not. Take frame rates from an external overlay with the profiler disconnected.
- Scanout state is logged only on transitions, as `Direct scan-out enabled` or `disabled` with no output name (`wlr_scene.c:3618`). `prev_scanout` starts false, so an output that never scanned out once logs nothing at all rather than logging a refusal, and on a multi-output machine the lines cannot be attributed. Every build records them, since the log file is unfiltered and `wlr_log_init` asks wlroots for every level (`src/main.cpp:303-305`). The neighboring `types/output/render.c` lines are wlroots' render lock, which Umbriel takes while an output animates, not the scene's decision.
- `umbriel tearing` reports per output `last_commit_tearing`, `last_presentation_presented`, and a `fallback_reason` naming whichever tearing veto applied. It says nothing about scanout.
- GPU zones need `EXT_disjoint_timer_query`. Without it the GPU timeline is empty and the CPU timeline is unaffected.
