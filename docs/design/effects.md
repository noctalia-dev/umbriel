# Window material implementation

Window and backdrop presets own one to eight linked programs. Existing `shader` configuration supplies the first/single program; `passes` supplies the complete ordered list. The head retains its tails, rejects nested or cross-renderer chains, and aggregates active uniform reads for scheduling. Compilation succeeds for the entire chain or leaves the preset inert.

## Slot modes

Slots 0–2 remain persistent window, overlay and border effects. Slots 3–13 retain upstream's transient animation events. New persistent slots 14–15 carry window and overlay continuations on glass/native-blur nodes.

`ViewEffects` binds continuations to the active backdrop nodes. `render_blur_entry` passes them to `fx_render_pass_add_blur`, which runs backdrop, window and overlay through `material_composite` before the final shape/alpha mask. An attached title bar shares the material rectangle with the client; title foreground and client surfaces draw afterwards. Border focus and timing still gate the overlay independently.

Without an enabled backdrop node, ordinary window/overlay slots stay on the surface tree. `render_in_place_slots` copies the underlying target once, evaluates both chains and applies the surface corner mask before drawing client descendants. Isolated window captures retain this separate binding and never copy the desktop backdrop.

The runner leases at most two full-target intermediate buffers and alternates between them. Intermediate passes render the full material rectangle, while only the final pass writes to the destination. Original raw and native-blurred inputs remain independently available. Feedback histories are lazy, separate per pass/output/capture role, and reset/move with their owner.

Closing snapshots continue to omit custom glass. Their window and overlay continuations transfer to ordinary underlay slots on the copied client rectangle, with frozen clocks and transferred histories. Output shaders continue to run over the finished scene.

See [the user contract](../user/effects.md#material-passes) and [prototype measurements](material-passes.md).
