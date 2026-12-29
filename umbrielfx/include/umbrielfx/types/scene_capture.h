#ifndef UMBRIELFX_TYPES_SCENE_CAPTURE_H
#define UMBRIELFX_TYPES_SCENE_CAPTURE_H

#include <wlr/types/wlr_ext_image_capture_source_v1.h>

struct wlr_scene_node;
struct wlr_box;
struct wlr_output_cursor;
struct wlr_scene_buffer;
struct wlr_scene_output;
struct wlr_scene_output_state_options;
struct wlr_scene;

/**
 * Render the whole output (NULL), a subtree of its scene at output size, or
 * an isolated window scene at its own bounds. The caller drops the XRGB buffer.
 */
struct wlr_buffer* umbrielfx_scene_snapshot(
    struct wlr_scene_output* output, struct wlr_scene_node* root,
    const struct wlr_scene_output_state_options* scene_options, struct wlr_box* bounds
);

/** Freeze the output cursor separately, before a selector can replace it. The caller drops the ARGB buffer. */
struct wlr_buffer* umbrielfx_cursor_snapshot(struct wlr_output_cursor* cursor);

enum { UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS = 64 };

/**
 * Immediately reject new copies, then stop sessions and destroy the owned
 * source at a safe event-loop boundary. The scene remains alive. NULL is accepted.
 */
void umbrielfx_scene_capture_source_revoke(struct wlr_ext_image_capture_source_v1* source);

/** Destroy a source only when no source resources or capture sessions reference it. */
bool umbrielfx_scene_capture_source_destroy_if_unused(struct wlr_ext_image_capture_source_v1* source);

/** Exclude a node's descendants from capture without changing local visibility. */
bool umbrielfx_scene_node_set_capture_excluded(struct wlr_scene_node* node, bool excluded);
bool umbrielfx_scene_node_capture_excluded(struct wlr_scene_node* node);
bool umbrielfx_scene_buffer_captured(struct wlr_scene_buffer* buffer, struct wlr_scene_output* output);
/** Share the owner's policy; retained nodes keep its last state after it dies. */
bool umbrielfx_scene_node_share_capture_policy(struct wlr_scene_node* node, struct wlr_scene_node* owner);
bool umbrielfx_scene_has_capture_exclusion(struct wlr_scene* scene);

/**
 * Set the render scale of a source created with
 * wlr_ext_image_capture_source_v1_create_with_scene_node().
 * The scale must be finite and positive. Active sessions receive updated buffer
 * constraints and a new frame; idle sources do not render until started.
 */
void umbrielfx_scene_capture_source_set_scale(struct wlr_ext_image_capture_source_v1* source, float scale);

/** Refresh an active source if its scene bounds have changed. */
void umbrielfx_scene_capture_source_refresh(struct wlr_ext_image_capture_source_v1* source);

/**
 * Rebind a source created with wlr_ext_image_capture_source_v1_create_with_scene_node() to a replacement renderer
 * and allocator, before the old ones are destroyed. A source that cannot use them is revoked.
 */
void umbrielfx_scene_capture_source_init_render(
    struct wlr_ext_image_capture_source_v1* source, struct wlr_allocator* allocator, struct wlr_renderer* renderer
);

#endif
