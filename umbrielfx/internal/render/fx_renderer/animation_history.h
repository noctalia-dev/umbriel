#ifndef UMBRIELFX_RENDER_ANIMATION_HISTORY_H
#define UMBRIELFX_RENDER_ANIMATION_HISTORY_H

#include "render/fx_renderer/effect.h"

#include <stdint.h>
#include <wayland-server-core.h>
#include <wlr/render/color.h>

struct fx_framebuffer;
struct fx_gles_render_pass;
struct fx_renderer;
struct wlr_output;

struct fx_animation_history {
  struct wl_list outputs;
  struct fx_animation_history* passes;
  unsigned pass_count;
};

// One role's buffers on one output.
struct fx_animation_output_history {
  struct wl_list link;
  struct wlr_output* output;
  unsigned role;
  struct fx_renderer* renderer;
  struct wl_listener output_destroy;
  struct wl_listener renderer_destroy;
  struct fx_framebuffer* buffers[2];
  unsigned previous;
  bool valid;
  bool allocation_failed;
  uint32_t format;
  enum wl_output_transform transform;
  // The last result of a cacheable composite (fx_effect_composite.cache),
  // valid once the pass that drew it submitted.
  struct fx_framebuffer* result;
  struct fx_effect_cache_key result_key;
  enum wlr_color_transfer_function result_sdr_tf;
  bool result_linear;
  bool result_valid;
  // The key of the last cacheable composite; a result is kept only when the
  // next one repeats it.
  struct fx_effect_cache_key last_key;
  bool has_last_key;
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

// The entry of `role` on `output`, bound to `renderer`. Null when there is none and `create` is false, or on
// allocation failure.
struct fx_animation_output_history* fx_animation_history_get_output(
    struct fx_animation_history* history, struct wlr_output* output, struct fx_renderer* renderer, unsigned role,
    bool create
);
bool fx_animation_history_matches(
    const struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
);
// Drops the entry's buffers and takes a new format.
void fx_animation_history_set_format(
    struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
);
void fx_animation_output_history_drop_result(struct fx_animation_output_history* output_history);

// What a pass drew becomes the entry's state only once the pass submitted.
bool fx_animation_history_queue_update(
    struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history, unsigned previous
);
bool fx_animation_history_queue_result(
    struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history,
    const struct fx_effect_cache_key* key, enum wlr_color_transfer_function sdr_tf, bool linear
);
void fx_animation_history_commit_updates(struct fx_gles_render_pass* pass, bool success);

#endif
