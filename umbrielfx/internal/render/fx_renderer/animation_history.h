#ifndef UMBRIELFX_RENDER_ANIMATION_HISTORY_H
#define UMBRIELFX_RENDER_ANIMATION_HISTORY_H

#include <wayland-server-core.h>

struct wlr_output;

struct fx_animation_history {
  struct wl_list outputs;
  struct fx_animation_history* passes;
  unsigned pass_count;
};

void fx_animation_history_init(struct fx_animation_history* history);
void fx_animation_history_finish(struct fx_animation_history* history);
void fx_animation_history_reset(struct fx_animation_history* history);
// Destroys the entries of `role` on `output`; a NULL output matches every output.
void fx_animation_history_reset_role(struct fx_animation_history* history, struct wlr_output* output, unsigned role);
void fx_animation_history_move(struct fx_animation_history* destination, struct fx_animation_history* source);
// Drops the kept results (fx_effect_composite.cache) of every entry on `output`.
void fx_animation_history_drop_results(struct fx_animation_history* history, struct wlr_output* output);
// Whether an entry on `output` holds a result buffer.
bool fx_animation_history_has_results(const struct fx_animation_history* history, const struct wlr_output* output);

#endif
