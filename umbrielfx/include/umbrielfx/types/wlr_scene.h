/*
 * This an unstable interface of wlroots. No guarantees are made regarding the
 * future consistency of this API.
 */
#ifndef WLR_USE_UNSTABLE
#error "Add -DWLR_USE_UNSTABLE to enable unstable wlroots features"
#endif

#ifndef WLR_TYPES_WLR_SCENE_H
#define WLR_TYPES_WLR_SCENE_H

/**
 * The scene-graph API provides a declarative way to display surfaces. The
 * compositor creates a scene, adds surfaces, then renders the scene on
 * outputs.
 *
 * The scene-graph API only supports basic 2D composition operations (like the
 * KMS API or the Wayland protocol does). For anything more complicated,
 * compositors need to implement custom rendering logic.
 */

#include "umbrielfx/types/fx/blur_data.h"
#include "umbrielfx/types/fx/clipped_region.h"
#include "umbrielfx/types/linked_node.h"

#include <pixman.h>
#include <time.h>
#include <wayland-server-core.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/util/addon.h>
#include <wlr/util/box.h>

struct wlr_output;
struct wlr_output_layout;
struct wlr_output_layout_output;
struct wlr_xdg_surface;
struct wlr_layer_surface_v1;
struct wlr_drag_icon;
struct wlr_surface;

struct wlr_scene_node;
struct wlr_scene_buffer;
struct wlr_scene_output_layout;

struct wlr_presentation;
struct wlr_linux_dmabuf_v1;
struct wlr_gamma_control_manager_v1;
struct wlr_color_manager_v1;
struct wlr_output_state;

typedef bool (*wlr_scene_buffer_point_accepts_input_func_t)(struct wlr_scene_buffer* buffer, double* sx, double* sy);

typedef void (*wlr_scene_buffer_iterator_func_t)(struct wlr_scene_buffer* buffer, int sx, int sy, void* user_data);

enum wlr_scene_node_type {
  // Keep wlroots node values stable because its separately compiled scene
  // helpers inspect nodes created by SceneFX.
  WLR_SCENE_NODE_TREE = 0,
  WLR_SCENE_NODE_RECT = 1,
  WLR_SCENE_NODE_BUFFER = 2,
  WLR_SCENE_NODE_BORDER,
  WLR_SCENE_NODE_SHADOW,
  WLR_SCENE_NODE_OPTIMIZED_BLUR,
  WLR_SCENE_NODE_BLUR,
};

/** A node is an object in the scene. */
struct wlr_scene_node {
  enum wlr_scene_node_type type;
  struct wlr_scene_tree* parent;

  struct wl_list link; // wlr_scene_tree.children

  bool enabled;
  int x, y; // relative to parent

  struct {
    struct wl_signal destroy;
  } events;

  void* data;

  struct wlr_addon_set addons;

  struct {
    pixman_region32_t visible;
  } WLR_PRIVATE;
};

enum wlr_scene_debug_damage_option {
  WLR_SCENE_DEBUG_DAMAGE_NONE,
  WLR_SCENE_DEBUG_DAMAGE_RERENDER,
  WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT
};

/** Whether a frame scanned a client buffer out directly, and if not, the first reason it could not. */
enum wlr_scene_direct_scanout_status {
  WLR_SCENE_DIRECT_SCANOUT_ACTIVE,
  // Turned off for the output, or for the scene through WLR_SCENE_DISABLE_DIRECT_SCANOUT.
  WLR_SCENE_DIRECT_SCANOUT_DISABLED,
  // Nothing on the output, or the one visible node is not a client buffer.
  WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE,
  // More than one node is visible on the output.
  WLR_SCENE_DIRECT_SCANOUT_COMPOSITED,
  WLR_SCENE_DIRECT_SCANOUT_EFFECTS,
  // A color transform, gamma LUT, HDR white point, or buffer color description needs conversion.
  WLR_SCENE_DIRECT_SCANOUT_COLOR,
  // An HDR output is being captured as SDR.
  WLR_SCENE_DIRECT_SCANOUT_CAPTURE,
  // An ancestor clip crops the buffer.
  WLR_SCENE_DIRECT_SCANOUT_CROPPED,
  WLR_SCENE_DIRECT_SCANOUT_TRANSFORM,
  // The frame also changes the mode, enabled state, or render format.
  WLR_SCENE_DIRECT_SCANOUT_MODESET,
  // Something holds the output's render lock, such as a capture or an animation.
  WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED,
  WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR,
  // The backend test rejected the buffer, for instance its format or modifier.
  WLR_SCENE_DIRECT_SCANOUT_REJECTED,
  WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE,
};

/**
 * How a scene samples a source that shrinks into its destination (a client
 * rendering above the output scale, a scaled-down window, a thumbnail).
 */
enum wlr_scene_downsample_mode {
  /** Single-tap linear fetch (default). */
  WLR_SCENE_DOWNSAMPLE_BILINEAR,
  /** Area (box) average over the source's whole texel footprint. */
  WLR_SCENE_DOWNSAMPLE_BOX,
  /** Single-tap nearest fetch. */
  WLR_SCENE_DOWNSAMPLE_NEAREST,
};

/**
 * A sub-tree in the scene-graph.
 *
 * Do not add members here. struct wlr_scene embeds this struct by value, so its
 * size decides the offset of every following wlr_scene member. Compositors link
 * scene helpers from wlroots proper (wlr_scene_subsurface_tree_create,
 * wlr_scene_xdg_surface_create), and those were compiled against wlroots' own
 * definition. Growing this struct silently repoints their reads of
 * wlr_scene.outputs and friends. Per-tree state goes in a wlr_addon on
 * wlr_scene_tree.node instead, as wlr_scene_tree_set_clip does.
 */
struct wlr_scene_tree {
  struct wlr_scene_node node;

  struct wl_list children; // wlr_scene_node.link
};

/** The root scene-graph node. */
struct wlr_scene {
  struct wlr_scene_tree tree;

  struct wl_list outputs; // wlr_scene_output.link

  // May be NULL
  struct wlr_linux_dmabuf_v1* linux_dmabuf_v1;
  struct wlr_gamma_control_manager_v1* gamma_control_manager_v1;
  struct wlr_color_manager_v1* color_manager_v1;

  bool restack_xwayland_surfaces;

  struct {
    struct wl_listener linux_dmabuf_v1_destroy;
    struct wl_listener gamma_control_manager_v1_destroy;
    struct wl_listener gamma_control_manager_v1_set_gamma;
    struct wl_listener color_manager_v1_destroy;

    enum wlr_scene_debug_damage_option debug_damage_option;
    bool direct_scanout;
    bool calculate_visibility;
    bool highlight_transparent_region;

    struct blur_data blur_data;

    // Painted where no node covers the output. A rect matching it exactly
    // is dropped from the render list instead of drawn.
    float background_color[4];
    size_t capture_protected_nodes;
    bool capture_policy_failed;

    // Node updates deferred by umbrielfx_scene_begin_update_batch().
    int update_batch_depth;
    pixman_region32_t batch_update_region;
    pixman_region32_t batch_damage;
    // May be NULL: the scale clients should render at for a surface presented
    // on a given output (its render scale, which may depend on the surface).
    double (*preferred_scale_provider)(struct wlr_output* output, struct wlr_surface* surface, void* data);
    void* preferred_scale_provider_data;

    // How minified scene buffers sample their source; see
    // wlr_scene_set_downsample_mode. Zero is WLR_SCENE_DOWNSAMPLE_BILINEAR.
    enum wlr_scene_downsample_mode downsample_mode;
  } WLR_PRIVATE;
};

/** A scene-graph node displaying a single surface. */
struct wlr_scene_surface {
  struct wlr_scene_buffer* buffer;
  struct wlr_surface* surface;

  struct {
    struct wlr_box clip; // in scene units
    double scale;        // surface-local units per scene unit

    struct wlr_addon addon;

    struct wl_listener outputs_update;
    struct wl_listener output_sample;
    struct wl_listener frame_done;
    struct wl_listener surface_destroy;
    struct wl_listener surface_commit;
  } WLR_PRIVATE;
};

/** A scene-graph node displaying a solid-colored rectangle */
struct wlr_scene_rect {
  struct wlr_scene_node node;
  int width, height;
  float color[4];

  struct fx_corner_radii corners;
  bool accepts_input;
  struct clipped_region clipped_region;
};

/** A scene-graph node displaying a two-color rounded border in one pass */
struct wlr_scene_border {
  struct wlr_scene_node node;
  int width, height;
  int inner_width, outer_width;
  float inner_color[4];
  float outer_color[4];
  struct clipped_region clipped_region;
  struct fx_corner_radii seam_corners;
  struct fx_corner_radii outer_corners;
};

/** A scene-graph node displaying a shadow */
struct wlr_scene_shadow {
  struct wlr_scene_node node;
  int width, height;
  int corner_radius;
  float color[4];
  float blur_sigma;

  struct clipped_region clipped_region;
  // Expand the rounded content box after output pixel alignment.
  int clip_outset;
};

struct fx_shell_tile {
  struct wlr_box box;          // Physical pixels in output orientation.
  struct wlr_texture* texture; // RGB: coverage, stroke, shadow.
};

// Logical coordinates relative to the node. Colors are straight RGBA.
struct fx_shell_material {
  int edge; // top, bottom, left, right
  float x, y, width, height, radius, frame;
  float panel_start, panel_end, depth, panel_radius;
  float tint[4], border[4], border_width;
  float shadow_color[3], shadow_alpha, shadow_x, shadow_y, shadow_softness;
  bool blur;
  bool detached;
  float reveal;     // Signed distance from the named body edge, including shadow.
  float corners[4]; // TL, TR, BR, BL. Negative radii flare beyond the bar.
  // Replaces analytic geometry. Array and textures are borrowed until the next setter or node destruction.
  const struct fx_shell_tile* tiles;
  size_t tile_count;
};

struct wlr_scene_blur {
  struct wlr_scene_node node;
  int width, height;

  struct fx_corner_radii corners;
  struct clipped_region clipped_region;

  float strength;
  float alpha;
  float ignore_alpha;

  bool should_only_blur_bottom_layer;

  struct linked_node transparency_mask_source;
  bool has_shell_material;
  struct fx_shell_material shell;
  // Node-local region that contributes independently of the client alpha mask.
  // Used for a compositor-owned title bar in a shared window backdrop.
  struct wlr_box unmasked_box;
};

/** A scene-graph node telling SceneFX to render the optimized blur */
struct wlr_scene_optimized_blur {
  struct wlr_scene_node node;
  int width, height;

  bool dirty;
};

struct wlr_scene_outputs_update_event {
  struct wlr_scene_output** active;
  size_t size;
};

struct wlr_scene_output_sample_event {
  struct wlr_scene_output* output;
  bool direct_scanout;
  struct wlr_drm_syncobj_timeline* release_timeline;
  uint64_t release_point;
};

struct wlr_scene_frame_done_event {
  struct wlr_scene_output* output;
  struct timespec when;
};

/** A scene-graph node displaying a buffer */
struct wlr_scene_buffer {
  struct wlr_scene_node node;

  // May be NULL
  struct wlr_buffer* buffer;

  struct {
    struct wl_signal outputs_update; // struct wlr_scene_outputs_update_event
    struct wl_signal output_enter;   // struct wlr_scene_output
    struct wl_signal output_leave;   // struct wlr_scene_output
    struct wl_signal output_sample;  // struct wlr_scene_output_sample_event
    struct wl_signal frame_done;     // struct wlr_scene_frame_done_event
  } events;

  // May be NULL
  wlr_scene_buffer_point_accepts_input_func_t point_accepts_input;

  /**
   * The output that the largest area of this buffer is displayed on.
   * This may be NULL if the buffer is not currently displayed on any
   * outputs.
   */
  struct wlr_scene_output* primary_output;

  float opacity;
  enum wlr_scale_filter_mode filter_mode;
  struct wlr_fbox src_box;
  int dst_width, dst_height;
  enum wl_output_transform transform;
  pixman_region32_t opaque_region;

  enum wlr_color_transfer_function transfer_function;
  enum wlr_color_named_primaries primaries;
  enum wlr_color_encoding color_encoding;
  enum wlr_color_range color_range;

  struct {
    uint64_t active_outputs;
    struct wlr_texture* texture;
    struct wlr_linux_dmabuf_feedback_v1_init_options prev_feedback_options;

    bool own_buffer;
    int buffer_width, buffer_height;
    bool buffer_is_opaque;

    struct wlr_drm_syncobj_timeline* wait_timeline;
    uint64_t wait_point;

    struct wl_listener buffer_release;
    struct wl_listener renderer_destroy;

    // True if the underlying buffer is a wlr_single_pixel_buffer_v1
    bool is_single_pixel_buffer;
    // If is_single_pixel_buffer is set, contains the color of the buffer
    // as {R, G, B, A} where the max value of each component is UINT32_MAX
    uint32_t single_pixel_buffer_color[4];
  } WLR_PRIVATE;

  struct fx_corner_radii corners;
  /**
   * Rounded rectangle `corners` describes, in node-relative coordinates. An
   * empty box rounds the buffer's own destination box. While `corners` has a
   * radius the draw is also confined to the box, so a buffer that does not
   * reach a box corner keeps that corner square.
   */
  struct wlr_box corner_box;
  struct linked_node blur;

  /**
   * Additional luminance scaling applied while compositing this buffer.
   * The identity value is 1.0.
   */
  float luminance_multiplier;

  // Optional primary coordinates and luminances. A zero reference leaves the
  // transfer function's default luminances in effect.
  bool has_custom_primaries;
  struct wlr_color_primaries custom_primaries;
  struct wlr_color_luminances luminances;
  // Windows-scRGB uses absolute light on PQ outputs, independent of SDR white.
  bool absolute_luminance;
  // Decode for a curve the named transfer function cannot express: an EOTF
  // exponent (0 = none) or a refcounted 3x1D LUT (NULL = none).
  float transfer_function_power;
  struct wlr_color_transform* decode_transform;
  // Outputs whose capture composition sampled this buffer in their latest frame.
  uint64_t capture_outputs;
  // Sample against fractional presentation geometry instead of its rounded raster bounds.
  bool continuous_sampling;
  // A standalone popup rounds its raster size independently of its position.
  bool independent_size;
  // Fixed desktop destination extent in source-buffer axes, for continuous mirrors.
  int sampling_reference_width, sampling_reference_height;
};

/** A viewport for an output in the scene-graph */
struct wlr_scene_output {
  struct wlr_output* output;
  struct wl_list link; // wlr_scene.outputs
  struct wlr_scene* scene;
  struct wlr_addon addon;

  struct wlr_damage_ring damage_ring;

  int x, y;

  struct {
    struct wl_signal destroy;
  } events;

  struct {
    pixman_region32_t pending_commit_damage;

    uint8_t index;

    /**
     * When scanout is applicable, we increment this every time a frame is rendered until
     * DMABUF_FEEDBACK_DEBOUNCE_FRAMES is hit to debounce the scanout dmabuf feedback. Likewise,
     * when scanout is no longer applicable, we decrement this until zero is hit to debounce
     * composition dmabuf feedback.
     */
    uint8_t dmabuf_feedback_debounce;
    bool prev_scanout;

    bool gamma_lut_changed;
    struct wlr_gamma_control_v1* gamma_lut;
    struct wlr_color_transform* gamma_lut_color_transform;

    struct wlr_color_transform* prev_gamma_lut_color_transform;
    struct wlr_color_transform* prev_supplied_color_transform;
    struct wlr_color_transform* combined_color_transform;

    struct wl_listener output_commit;
    struct wl_listener output_damage;
    struct wl_listener output_needs_frame;

    struct wl_list damage_highlight_regions;

    struct wl_array render_list;

    struct wlr_drm_syncobj_timeline* in_timeline;
    uint64_t in_point;
    struct wlr_drm_syncobj_timeline* out_timeline;
    uint64_t out_point;

    // Fields Umbriel adds must stay after every wlroots field so this
    // struct remains a strict prefix extension of wlroots'. The scene
    // helpers Umbriel reuses from wlroots (wlr_scene_attach_output_layout,
    // wlr_scene_output_layout_add_output) read this struct at wlroots
    // offsets.
    float sdr_white_level;
    bool color_transform_dirty;
    bool direct_scanout_enabled;
    // The outcome of the latest frame's scanout attempt, and the buffer it scanned out. The buffer is valid only until
    // the scene changes, so read it right after wlr_scene_output_build_state().
    enum wlr_scene_direct_scanout_status direct_scanout_status;
    struct wlr_scene_buffer* direct_scanout_buffer;
    // A screen or cursor effect is set on this output.
    bool output_effects_configured;
    float hdr_white_point[3];
    bool hdr_white_point_active;
    bool hdr_white_point_cursor_locked;
    struct wl_listener output_destroy;
    bool capture_exclusion_active;
    // The last composed buffer the output committed, locked. A frame without
    // damage commits it again instead of composing an identical one.
    struct wlr_buffer* repeat_buffer;
    // The buffer the last build_state composed; compared, never dereferenced.
    struct wlr_buffer* composed_buffer;
  } WLR_PRIVATE;
};

struct wlr_scene_timer {
  int64_t pre_render_duration;
  struct wlr_render_timer* render_timer;
};

/** A layer shell scene helper */
struct wlr_scene_layer_surface_v1 {
  struct wlr_scene_tree* tree;
  struct wlr_layer_surface_v1* layer_surface;

  struct {
    struct wl_listener tree_destroy;
    struct wl_listener layer_surface_destroy;
    struct wl_listener layer_surface_map;
    struct wl_listener layer_surface_unmap;
  } WLR_PRIVATE;
};

/**
 * Immediately destroy the scene-graph node.
 */
void wlr_scene_node_destroy(struct wlr_scene_node* node);
/**
 * Enable or disable this node. If a node is disabled, all of its children are
 * implicitly disabled as well.
 */
void wlr_scene_node_set_enabled(struct wlr_scene_node* node, bool enabled);
/**
 * Set the position of the node relative to its parent.
 */
void wlr_scene_node_set_position(struct wlr_scene_node* node, int x, int y);

/**
 * Apply a fractional presentation correction to this node and its descendants.
 * Translation is in node-local logical coordinates, before ancestor transforms.
 * Logical positions and sizes are unchanged. Identity (0, 0, 1, 1) clears it.
 * Returns false on allocation failure.
 */
bool wlr_scene_node_set_fractional_transform(
    struct wlr_scene_node* node, double x, double y, double scale_x, double scale_y
);

/** Map a layout-coordinate box through this node's effective presentation without rounding. */
void wlr_scene_node_get_presentation_box(
    struct wlr_scene_node* node, const struct wlr_box* box, struct wlr_fbox* presented
);

/**
 * Freeze the source's effective presentation, including ancestor corrections,
 * onto a snapshot. Their local origins present at the same layout point.
 * Compensates for the snapshot parent's transform. Returns false on allocation failure.
 */
bool wlr_scene_node_copy_fractional_transform_for_snapshot(struct wlr_scene_node* node, struct wlr_scene_node* source);
/**
 * Move the node right above the specified sibling.
 * Asserts that node and sibling are distinct and share the same parent.
 */
void wlr_scene_node_place_above(struct wlr_scene_node* node, struct wlr_scene_node* sibling);
/**
 * Move the node right below the specified sibling.
 * Asserts that node and sibling are distinct and share the same parent.
 */
void wlr_scene_node_place_below(struct wlr_scene_node* node, struct wlr_scene_node* sibling);
/**
 * Move the node above all of its sibling nodes.
 */
void wlr_scene_node_raise_to_top(struct wlr_scene_node* node);
/**
 * Move the node below all of its sibling nodes.
 */
void wlr_scene_node_lower_to_bottom(struct wlr_scene_node* node);
/**
 * Move the node to another location in the tree.
 */
void wlr_scene_node_reparent(struct wlr_scene_node* node, struct wlr_scene_tree* new_parent);
/**
 * Get the node's layout-local coordinates.
 *
 * True is returned if the node and all of its ancestors are enabled.
 */
bool wlr_scene_node_coords(struct wlr_scene_node* node, int* lx, int* ly);
/**
 * Listen for visual updates to this node or its descendants. The event data
 * points to the changed node. Frame callback requests without visual changes
 * emit nothing. Changes to ancestors are not observed. A visual change may
 * emit more than once. Remove the listener before destroying this node, and
 * do not destroy or reparent the changed node from the callback.
 * Returns false if the observer cannot be allocated.
 */
bool wlr_scene_node_add_update_listener(struct wlr_scene_node* node, struct wl_listener* listener);
/**
 * Listen for changes to what this node or its descendants accept as input that
 * come without a visual update, such as a surface commit that changes only its
 * input region or a change of input transparency. They damage nothing. The
 * event data points to the changed node.
 * The same rules as for update listeners apply.
 * Returns false if the observer cannot be allocated.
 */
bool wlr_scene_node_add_input_listener(struct wlr_scene_node* node, struct wl_listener* listener);

/**
 * Update an input-transparent black backdrop below node, outside its transforms
 * and captures. box is in layout coordinates; alpha is in [0, 1]. NULL disables
 * it. Refresh after arranging/animating, before rendering. Ancestor clips and
 * owner coverage limit visibility. The backdrop is destroyed with the owner.
 * Returns false on allocation failure.
 */
bool wlr_scene_node_set_dim_behind(struct wlr_scene_node* node, const struct wlr_box* box, float alpha);
/**
 * Call `iterator` on each buffer in the scene-graph, with the buffer's
 * position in layout coordinates. The function is called from root to leaves
 * (in rendering order).
 */
void wlr_scene_node_for_each_buffer(
    struct wlr_scene_node* node, wlr_scene_buffer_iterator_func_t iterator, void* user_data
);
/**
 * Find the topmost node in this scene-graph that contains the point at the
 * given layout-local coordinates. (For surface nodes, this means accepting
 * input events at that point.) Returns the node and coordinates relative to the
 * returned node, or NULL if no node is found at that location.
 */
struct wlr_scene_node* wlr_scene_node_at(struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny);
/** Let hit tests pass through this subtree while leaving it visible. */
bool wlr_scene_node_set_input_transparent(struct wlr_scene_node* node, bool transparent);

/** Hit-test while ignoring a subtree, without changing scene visibility or damage. */
struct wlr_scene_node* wlr_scene_node_at_excluding(
    struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny, const struct wlr_scene_node* excluded
);

/**
 * Check that every scene helper resolves into umbrielfx rather than libwlroots.
 *
 * umbrielfx's scene structs carry trailing fields wlroots knows nothing about,
 * so a node allocated by wlroots is short and umbrielfx reads those fields past
 * the end of it. Call this before building a scene: it returns NULL when the
 * helpers are sound, otherwise a message naming the first one that came from
 * elsewhere. The message points at a static buffer and stays valid.
 */
const char* umbrielfx_scene_check_helpers(void);

/**
 * Create a new scene-graph.
 *
 * The graph is also a struct wlr_scene_node. Associated resources can be
 * destroyed through wlr_scene_node_destroy().
 */
struct wlr_scene* wlr_scene_create(void);

// Sets the color painted where no node covers an output. Defaults to opaque
// black. Fully damages every output.
void wlr_scene_set_background_color(struct wlr_scene* scene, const float color[4]);

// Defers the visibility, output membership, and damage work of every node
// update until the matching umbrielfx_scene_end_update_batch(), which does it
// once over the union of what changed. A layout pass that moves many nodes
// then walks the scene once instead of once per change. Batches nest, and
// only the outermost end flushes. Visibility, output membership, and damage
// are stale until then, so nothing may render the scene in between.
void umbrielfx_scene_begin_update_batch(struct wlr_scene* scene);
void umbrielfx_scene_end_update_batch(struct wlr_scene* scene);

// Sets the global blur parameters
void wlr_scene_set_blur_data(
    struct wlr_scene* scene, int num_passes, int radius, float noise, float brightness, float contrast, float saturation
);

// Sets the global blur num_passes parameter
void wlr_scene_set_blur_num_passes(struct wlr_scene* scene, int num_passes);

// Sets the global blur radius parameter
void wlr_scene_set_blur_radius(struct wlr_scene* scene, int radius);

// Sets the global blur noise parameter
void wlr_scene_set_blur_noise(struct wlr_scene* scene, float noise);

// Sets the global blur brightness parameter
void wlr_scene_set_blur_brightness(struct wlr_scene* scene, float brightness);

// Sets the global blur contrast parameter
void wlr_scene_set_blur_contrast(struct wlr_scene* scene, float contrast);

// Sets the global blur saturation parameter
void wlr_scene_set_blur_saturation(struct wlr_scene* scene, float saturation);

/**
 * Handles linux_dmabuf_v1 feedback for all surfaces in the scene.
 *
 * Asserts that a struct wlr_linux_dmabuf_v1 hasn't already been set for the scene.
 */
void wlr_scene_set_linux_dmabuf_v1(struct wlr_scene* scene, struct wlr_linux_dmabuf_v1* linux_dmabuf_v1);

/**
 * Handles gamma_control_v1 for all outputs in the scene.
 *
 * Asserts that a struct wlr_gamma_control_manager_v1 hasn't already been set
 * for the scene.
 */
void wlr_scene_set_gamma_control_manager_v1(
    struct wlr_scene* scene, struct wlr_gamma_control_manager_v1* gamma_control
);

/**
 * Handles color_management_v1 feedback for all surfaces in the scene.
 *
 * Asserts that a struct wlr_color_manager_v1 hasn't already been set for the scene.
 */
void wlr_scene_set_color_manager_v1(struct wlr_scene* scene, struct wlr_color_manager_v1* manager);

/**
 * Overrides the preferred client scale derived when a surface's outputs
 * change. `get` answers with the scale clients should render at for the given
 * output; answers of 0 or below exclude that output from the derivation. A
 * scene without a provider is a render-only mirror: it keeps output membership
 * for frame pacing but publishes no scale hints to its surfaces' clients.
 */
void wlr_scene_set_preferred_scale_provider(
    struct wlr_scene* scene, double (*get)(struct wlr_output* output, struct wlr_surface* surface, void* data),
    void* data
);

/** Re-send client scale hints, using fallback_output before a surface enters an output. */
void wlr_scene_notify_surface_scale(
    struct wlr_scene* scene, struct wlr_surface* surface, struct wlr_output* fallback_output
);

/**
 * Chooses how minified scene buffers are sampled. Sources that are not
 * minified and buffers that pin WLR_SCALE_FILTER_NEAREST are unaffected.
 * Changing the mode damages every output of the scene, because a mirror such
 * as a window-capture source renders only when its scene has damage.
 * Defaults to WLR_SCENE_DOWNSAMPLE_BILINEAR in the library; Umbriel's shell
 * sets the mode from `appearance.downsample`, which defaults to box.
 */
void wlr_scene_set_downsample_mode(struct wlr_scene* scene, enum wlr_scene_downsample_mode mode);

/**
 * Whether a source box samples less than the whole buffer, i.e. has a crop
 * edge that box taps could reach past. A scene surface always carries a source
 * box — wlr_surface_get_buffer_source_box() reports the full buffer when the
 * client set no viewport — so this compares extents instead of testing for an
 * empty box. A whole-buffer source needs no sampling clamp: taps that leave it
 * land in the texture's own edge, which GL_CLAMP_TO_EDGE already duplicates.
 */
static inline bool wlr_scene_source_box_is_cropped(const struct wlr_fbox* box, int texture_width, int texture_height) {
  if (wlr_fbox_empty(box)) {
    return false;
  }
  return box->x > 0.0 || box->y > 0.0 || box->width < texture_width || box->height < texture_height;
}

/**
 * Add a node displaying nothing but its children.
 */
struct wlr_scene_tree* wlr_scene_tree_create(struct wlr_scene_tree* parent);

/**
 * Set the rectangular clip of a scene tree, in coordinates local to the tree.
 *
 * Pass NULL or an empty box to remove the clip. Descendants are constrained to
 * the intersection of every clip above them.
 *
 * The clip is a pure scissor: it constrains rendering, damage, output
 * membership (enter/leave), frame callbacks and hit testing of every
 * descendant, and it never resizes or rescales a buffer, so src_box and
 * dest_size are untouched. It is stored in a wlr_addon on the tree's node.
 */
void wlr_scene_tree_set_clip(struct wlr_scene_tree* tree, const struct wlr_box* clip);

/**
 * Clip a node and its descendants to a region in node-local logical coordinates.
 *
 * This scissor intersects all rectangular tree clips and region clips above it.
 * Pass NULL to remove it. An empty region hides the whole subtree. The caller
 * keeps ownership of the region; its contents are copied. Neither source boxes
 * nor destination sizes change. Rendering, opaque occlusion, damage, output
 * membership, frame callbacks, and hit testing follow the clipped geometry.
 * Returns false on allocation failure, leaving the previous clip unchanged.
 */
bool wlr_scene_node_set_clip_region(struct wlr_scene_node* node, const pixman_region32_t* region);
/**
 * The node's own region clip, or NULL when unset. The returned region belongs
 * to the node and remains valid until its clip changes or the node is destroyed.
 */
const pixman_region32_t* wlr_scene_node_get_clip_region(const struct wlr_scene_node* node);

/**
 * Add a node displaying a single surface to the scene-graph.
 *
 * The child sub-surfaces are ignored. See wlr_scene_subsurface_tree_create()
 *
 * Note that this helper does multiple things on behalf of the compositor. Some
 * of these include protocol implementations where compositors just need to enable
 * the protocols:
 *  - wp_viewporter
 *  - wp_presentation_time
 *  - wp_fractional_scale_v1
 *  - wp_alpha_modifier_v1
 *  - wp_linux_drm_syncobj_v1
 *  - zwp_linux_dmabuf_v1 presentation feedback with wlr_scene_set_linux_dmabuf_v1()
 *
 * This helper will also transparently:
 *  - Send preferred buffer scale¹
 *  - Send preferred buffer transform¹
 *  - Restack xwayland surfaces. See wlr_xwayland_surface_restack()²
 *  - Send output enter/leave events.
 *
 * ¹ Note that scale and transform sent to the surface will be based on the output
 * which has the largest visible surface area. Intelligent visibility calculations
 * influence this.
 * ² xwayland stacking order is undefined when the xwayland surfaces do not
 * intersect.
 */
struct wlr_scene_surface* wlr_scene_surface_create(struct wlr_scene_tree* parent, struct wlr_surface* surface);

/**
 * Set a compositor opacity multiplier in [0, 1] for scene surfaces under node.
 * The closest multiplier on the node or its ancestors takes precedence. An
 * explicit 1 overrides outer multipliers. It is combined with committed client
 * alpha before updating each scene surface's buffer.
 *
 * Changed multipliers refresh existing surfaces, including disabled nodes.
 * New surfaces inherit the multiplier when created. Plain scene buffers are
 * unaffected. The multiplier is stored in a node addon, independently of other
 * scenes displaying the same wlr_surface. Returns false on allocation failure.
 */
bool wlr_scene_node_set_surface_opacity(struct wlr_scene_node* node, float opacity);

struct wlr_scene_surface_color_state {
  // Zero leaves the transfer function unspecified and follows output SDR policy.
  enum wlr_color_transfer_function transfer_function;
  enum wlr_color_named_primaries primaries;
  float luminance_multiplier;
  const struct wlr_color_primaries* custom_primaries;
  struct wlr_color_luminances luminances;
  bool absolute_luminance;
  // Decode for a curve the named field cannot express: an EOTF exponent
  // (0 = none) or a 3x1D LUT transform (NULL = none). Both are exact, so a
  // description that carries one renders without substitution.
  float transfer_function_power;
  struct wlr_color_transform* decode_transform;
};

typedef void (*wlr_scene_surface_color_resolver_func_t)(
    struct wlr_surface* surface, struct wlr_scene_surface_color_state* state, void* data
);

/**
 * Resolve compositor-managed surface color before applying it to scene buffers.
 * The callback receives the surface's committed wlroots color state and may
 * replace it. It runs when a scene surface is created or reconfigured.
 *
 * Passing NULL removes the resolver. Existing surfaces can be refreshed with
 * wlr_scene_surface_update_color(). Returns false on allocation failure.
 */
bool wlr_scene_set_surface_color_resolver(
    struct wlr_scene* scene, wlr_scene_surface_color_resolver_func_t resolver, void* data
);

/**
 * Apply the surface's resolved committed color, damaging only changed state.
 * This also works for surfaces under disabled scene trees.
 */
void wlr_scene_surface_update_color(struct wlr_scene_surface* surface);

/**
 * If this node represents a wlr_scene_buffer, that buffer will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_buffer.
 */
struct wlr_scene_buffer* wlr_scene_buffer_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_tree, that tree will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_tree.
 */
struct wlr_scene_tree* wlr_scene_tree_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_rect, that rect will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_rect.
 */
struct wlr_scene_rect* wlr_scene_rect_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_border, that border will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_border.
 */
struct wlr_scene_border* wlr_scene_border_from_node(struct wlr_scene_node* node);

/**
 * If this node represents a wlr_scene_shadow, that shadow will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_shadow.
 */
struct wlr_scene_shadow* wlr_scene_shadow_from_node(struct wlr_scene_node* node);

struct wlr_scene_blur* wlr_scene_blur_from_node(struct wlr_scene_node* node);

/**
 * If this buffer is backed by a surface, then the struct wlr_scene_surface is
 * returned. If not, NULL will be returned.
 */
struct wlr_scene_surface* wlr_scene_surface_try_from_buffer(struct wlr_scene_buffer* scene_buffer);

/**
 * Call wlr_surface_send_frame_done() if the surface is visible.
 */
void wlr_scene_surface_send_frame_done(struct wlr_scene_surface* scene_surface, const struct timespec* when);

/**
 * Add a node displaying a solid-colored rectangle to the scene-graph.
 *
 * The color argument must be a premultiplied color value.
 */
struct wlr_scene_rect*
wlr_scene_rect_create(struct wlr_scene_tree* parent, int width, int height, const float color[4]);

/**
 * Change the width and height of an existing rectangle node.
 */
void wlr_scene_rect_set_size(struct wlr_scene_rect* rect, int width, int height);

/**
 * Change the corner radius of all corners of an existing rectangle node.
 */
void wlr_scene_rect_set_corner_radius(struct wlr_scene_rect* rect, int corner_radius);

/**
 * Change the rounded corners of an existing rectangle node.
 */
void wlr_scene_rect_set_corner_radii(struct wlr_scene_rect* rect, struct fx_corner_radii);

/**
 * Sets the region where to clip the rect.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_rect_set_clipped_region(struct wlr_scene_rect* rect, struct clipped_region clipped_region);

/**
 * Change the color of an existing rectangle node.
 *
 * The color argument must be a premultiplied color value.
 */
void wlr_scene_rect_set_color(struct wlr_scene_rect* rect, const float color[4]);

/**
 * Add a node displaying a two-color rounded border.
 *
 * Colors must be premultiplied. Widths are logical pixels. Geometry is set
 * separately so callers can update every shape field atomically.
 */
struct wlr_scene_border*
wlr_scene_border_create(struct wlr_scene_tree* parent, const float inner_color[4], const float outer_color[4]);

/**
 * The clipped region is the transparent content box and its inner corner radii.
 * Seam and outer radii describe the other two nested contours explicitly.
 */
void wlr_scene_border_set_geometry(
    struct wlr_scene_border* border, int width, int height, int inner_width, int outer_width,
    struct clipped_region clipped_region, struct fx_corner_radii seam_corners, struct fx_corner_radii outer_corners
);

void wlr_scene_border_set_colors(
    struct wlr_scene_border* border, const float inner_color[4], const float outer_color[4]
);

/**
 * Add a node displaying a shadow to the scene-graph.
 */
struct wlr_scene_shadow* wlr_scene_shadow_create(
    struct wlr_scene_tree* parent, int width, int height, int corner_radius, float blur_sigma, const float color[4]
);

/**
 * Change the width and height of an existing shadow node.
 */
void wlr_scene_shadow_set_size(struct wlr_scene_shadow* shadow, int width, int height);

/**
 * Change the corner radius of an existing shadow node.
 */
void wlr_scene_shadow_set_corner_radius(struct wlr_scene_shadow* shadow, int corner_radius);

/**
 * Change the blur_sigma of an existing shadow node.
 */
void wlr_scene_shadow_set_blur_sigma(struct wlr_scene_shadow* shadow, float blur_sigma);

/**
 * Change the color of an existing shadow node.
 */
void wlr_scene_shadow_set_color(struct wlr_scene_shadow* shadow, const float color[4]);

/**
 * Sets the region where to clip the shadow.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_shadow_set_clipped_region(struct wlr_scene_shadow* shadow, struct clipped_region clipped_region);

void wlr_scene_shadow_set_clip_outset(struct wlr_scene_shadow* shadow, int outset);

/**
 * Add a node displaying a blur to the scene-graph.
 */
struct wlr_scene_blur* wlr_scene_blur_create(struct wlr_scene_tree* parent, int width, int height);

// The caller damages old and new ink, including the offset silhouette expanded by shadow_softness plus AA.
void wlr_scene_blur_set_shell_material(struct wlr_scene_blur* blur, const struct fx_shell_material* material);

/**
 * Change the width and height of an existing blur node.
 */
void wlr_scene_blur_set_size(struct wlr_scene_blur* blur, int width, int height);

/**
 * Change the corner radius of all corners of an existing blur node.
 */
void wlr_scene_blur_set_corner_radius(struct wlr_scene_blur* blur, int corner_radius);

/**
 * Change the corners of an existing blur node.
 */
void wlr_scene_blur_set_corner_radii(struct wlr_scene_blur* blur, struct fx_corner_radii);

/**
 * Make the blur node only blur the bottom layer of the scene
 */
void wlr_scene_blur_set_should_only_blur_bottom_layer(struct wlr_scene_blur* blur, bool should_only_blur_bottom_layer);

/**
 * Set the transparency mask source for the blur, only rendering blur where the
 * Mask source is actually rendering (e.g. skip transparent spaces)
 */
void wlr_scene_blur_set_transparency_mask_source(struct wlr_scene_blur* blur, struct wlr_scene_buffer* source);

/**
 * get the transparency mask source for the blur
 */
struct wlr_scene_buffer* wlr_scene_blur_get_transparency_mask_source(struct wlr_scene_blur* blur);

/**
 * Sets the blur alpha from 1.0f -> 0.0f. This adjusts the actual alpha of the blur.
 * Default is 1.0f.
 *
 * Lower values without also adjusting the strength will look off.
 *
 * Can be used combined with strength to create a good-looking
 * fade-out effect.
 */
void wlr_scene_blur_set_alpha(struct wlr_scene_blur* blur, float alpha);

/**
 * Sets the blur strength from 1.0f -> 0.0f. This adjusts how strong the blur is
 * relative to the base 1.0 value.
 *
 * Can be used combined with alpha to create a good-looking
 * fade-out effect.
 */
void wlr_scene_blur_set_strength(struct wlr_scene_blur* blur, float strength);

/**
 * Skip blurring pixels whose transparency-mask alpha is below this threshold
 * (0.0..1.0). 0.0 blurs the whole node box. Only effective when a
 * transparency mask source is set. Default 0.0.
 */
void wlr_scene_blur_set_ignore_alpha(struct wlr_scene_blur* blur, float ignore_alpha);
void wlr_scene_blur_set_unmasked_box(struct wlr_scene_blur* blur, const struct wlr_box* box);

/**
 * Sets the region where to clip the blur.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_blur_set_clipped_region(struct wlr_scene_blur* blur, struct clipped_region clipped_region);

/**
 * If this node represents a wlr_scene_optimized_blur node, that node will
 * be returned. It is not legal to feed a node that does not represent
 * a wlr_scene_optimized_blur.
 */
struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_from_node(struct wlr_scene_node* node);

/**
 * Add a node indicating to the renderer to render optimized blur to the scene-graph.
 * NOTE: Has to be positioned where to draw the optimized blur. This allows
 * for unique effects like only blurring half of the output.
 */
struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_create(struct wlr_scene_tree* parent, int width, int height);

/**
 * Change the width and height of an existing blur node.
 * This calls `wlr_scene_optimized_blur_mark_dirty` as well
 */
void wlr_scene_optimized_blur_set_size(struct wlr_scene_optimized_blur* blur_node, int width, int height);

/**
 * Tells the renderer to re-render the optimized blur.
 * This is very expensive so should only be called when needed.
 *
 * An example use would be to call this when a "static" node changes, like a
 * wallpaper.
 */
void wlr_scene_optimized_blur_mark_dirty(struct wlr_scene_optimized_blur* blur_node);

/**
 * Add a node displaying a buffer to the scene-graph.
 *
 * If the buffer is NULL, this node will not be displayed.
 */
struct wlr_scene_buffer* wlr_scene_buffer_create(struct wlr_scene_tree* parent, struct wlr_buffer* buffer);

/**
 * Sets the buffer's backing buffer.
 *
 * If the buffer is NULL, the buffer node will not be displayed.
 */
void wlr_scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer);

/**
 * Sets the buffer's backing buffer with a custom damage region.
 *
 * The damage region is in buffer-local coordinates. If the region is NULL,
 * the whole buffer node will be damaged.
 */
void wlr_scene_buffer_set_buffer_with_damage(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer, const pixman_region32_t* region
);

/**
 * Options for wlr_scene_buffer_set_buffer_with_options().
 */
struct wlr_scene_buffer_set_buffer_options {
  // The damage region is in buffer-local coordinates. If the region is NULL,
  // the whole buffer node will be damaged.
  const pixman_region32_t* damage;

  // Wait for a timeline synchronization point before reading from the buffer.
  struct wlr_drm_syncobj_timeline* wait_timeline;
  uint64_t wait_point;
};

/**
 * Sets the buffer's backing buffer.
 *
 * If the buffer is NULL, the buffer node will not be displayed. If options is
 * NULL, empty options are used.
 */
void wlr_scene_buffer_set_buffer_with_options(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer,
    const struct wlr_scene_buffer_set_buffer_options* options
);

/**
 * Sets the buffer's opaque region. This is an optimization hint used to
 * determine if buffers which reside under this one need to be rendered or not.
 */
void wlr_scene_buffer_set_opaque_region(struct wlr_scene_buffer* scene_buffer, const pixman_region32_t* region);

/**
 * Set the source rectangle describing the region of the buffer which will be
 * sampled to render this node. This allows cropping the buffer.
 *
 * If NULL, the whole buffer is sampled. By default, the source box is NULL.
 */
void wlr_scene_buffer_set_source_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* box);

/**
 * Set the destination size describing the region of the scene-graph the buffer
 * will be painted onto. This allows scaling the buffer.
 *
 * If zero, the destination size will be the buffer size. By default, the
 * destination size is zero.
 */
void wlr_scene_buffer_set_dest_size(struct wlr_scene_buffer* scene_buffer, int width, int height);

/**
 * Set a transform which will be applied to the buffer.
 */
void wlr_scene_buffer_set_transform(struct wlr_scene_buffer* scene_buffer, enum wl_output_transform transform);

/**
 * Sets the opacity of this buffer
 */
void wlr_scene_buffer_set_opacity(struct wlr_scene_buffer* scene_buffer, float opacity);

/**
 * Sets the filter mode to use when scaling the buffer
 */
void wlr_scene_buffer_set_filter_mode(struct wlr_scene_buffer* scene_buffer, enum wlr_scale_filter_mode filter_mode);

/** Preserve continuous texture coordinates while fractional presentation bounds animate. */
void wlr_scene_buffer_set_continuous_sampling(struct wlr_scene_buffer* scene_buffer, bool enabled);

/**
 * Match the desktop's near-1:1 source adjustment without following animated raster
 * sizes. Reference dimensions are physical pixels in source-buffer axes. Zero
 * clears the reference and keeps the original source extent.
 */
void wlr_scene_buffer_set_sampling_reference_size(struct wlr_scene_buffer* scene_buffer, int width, int height);

/**
 * Sets the corner radius of all corners to round of this buffer
 */
void wlr_scene_buffer_set_corner_radius(struct wlr_scene_buffer* scene_buffer, int radii);

/**
 * Sets the corner radii of this buffer
 */
void wlr_scene_buffer_set_corner_radii(struct wlr_scene_buffer* scene_buffer, struct fx_corner_radii corner_radii);

/**
 * Sets the box the corner radii of this buffer describe, in node-relative
 * coordinates. NULL or an empty box rounds the buffer's own destination box.
 */
void wlr_scene_buffer_set_corner_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_box* box);

/**
 * Set the buffer's declared transfer function. Zero follows output SDR policy;
 * WLR_COLOR_TRANSFER_FUNCTION_SRGB explicitly selects the piecewise sRGB curve.
 */
void wlr_scene_buffer_set_transfer_function(
    struct wlr_scene_buffer* scene_buffer, enum wlr_color_transfer_function transfer_function
);

/**
 * Decode a source whose curve is exactly a power when no named transfer
 * function states it. Zero clears it; a curve with neither a name nor a power
 * decodes through wlr_scene_buffer_set_decode_transform instead.
 */
void wlr_scene_buffer_set_transfer_function_power(struct wlr_scene_buffer* scene_buffer, float power);

/**
 * Decode a source through a 3x1D LUT transform, for a curve that is neither
 * named nor a power. The buffer holds a reference; NULL releases it.
 */
void wlr_scene_buffer_set_decode_transform(
    struct wlr_scene_buffer* scene_buffer, struct wlr_color_transform* transform
);

void wlr_scene_buffer_set_primaries(struct wlr_scene_buffer* scene_buffer, enum wlr_color_named_primaries primaries);

void wlr_scene_buffer_set_luminance_multiplier(struct wlr_scene_buffer* scene_buffer, float multiplier);

/** NULL removes custom coordinates and restores the buffer's named primaries. */
void wlr_scene_buffer_set_custom_primaries(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_primaries* primaries
);

/** NULL or a zero reference restores transfer-function luminance defaults. */
void wlr_scene_buffer_set_luminances(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_luminances* luminances, bool absolute
);

/** Copy color metadata, including optional coordinates, luminances and YUV state. */
void wlr_scene_buffer_copy_color(struct wlr_scene_buffer* dst, const struct wlr_scene_buffer* src);

void wlr_scene_buffer_set_color_encoding(struct wlr_scene_buffer* scene_buffer, enum wlr_color_encoding encoding);

void wlr_scene_buffer_set_color_range(struct wlr_scene_buffer* scene_buffer, enum wlr_color_range range);

/**
 * Calls the buffer's frame_done signal.
 */
void wlr_scene_buffer_send_frame_done(struct wlr_scene_buffer* scene_buffer, struct wlr_scene_frame_done_event* event);

/**
 * Add a viewport for the specified output to the scene-graph.
 *
 * An output can only be added once to the scene-graph.
 */
struct wlr_scene_output* wlr_scene_output_create(struct wlr_scene* scene, struct wlr_output* output);
/**
 * Destroy a scene-graph output.
 */
void wlr_scene_output_destroy(struct wlr_scene_output* scene_output);
/**
 * Set the output's position in the scene-graph.
 */
void wlr_scene_output_set_position(struct wlr_scene_output* scene_output, int lx, int ly);

/**
 * Enable or disable direct scanout attempts for this scene output.
 *
 * Changing this fully damages and schedules the output.
 */
void wlr_scene_output_set_direct_scanout_enabled(struct wlr_scene_output* scene_output, bool enabled);

/**
 * The outcome of the latest frame's direct scanout attempt. Frames that change nothing keep the previous outcome.
 */
enum wlr_scene_direct_scanout_status
wlr_scene_output_direct_scanout_status(const struct wlr_scene_output* scene_output);

/**
 * The buffer the latest frame scanned out, or NULL. Valid only until the scene changes, so read it right after
 * wlr_scene_output_build_state().
 */
struct wlr_scene_buffer* wlr_scene_output_direct_scanout_buffer(const struct wlr_scene_output* scene_output);

/**
 * Set the SDR white level used for PQ input and output normalization.
 *
 * A value of zero selects the transfer function's default reference
 * luminance.
 */
void wlr_scene_output_set_sdr_white_level(struct wlr_scene_output* scene_output, float nits);

/**
 * Select the decoding curve for implicit SDR content and compositor colors on
 * PQ outputs. Supports sRGB and gamma 2.2, with gamma 2.2 as the default.
 * Explicit surface transfer functions and non-PQ outputs are unaffected.
 * Changes invalidate output caches and fully damage and schedule the output.
 * Returns false for an unsupported curve or allocation failure.
 */
bool wlr_scene_output_set_sdr_transfer_function(
    struct wlr_scene_output* scene_output, enum wlr_color_transfer_function transfer_function
);

/**
 * Set the HDR display white point from normalized sRGB-encoded RGB values.
 * The neutral value is {1, 1, 1}. Only PQ outputs are adjusted. The adjustment
 * changes the display transform, preserving HDR highlight range and leaving
 * the SDR capture view unchanged. A non-neutral adjustment requires composition
 * and software cursors. Changing the value fully damages and schedules output.
 */
void wlr_scene_output_set_hdr_white_point(struct wlr_scene_output* scene_output, const float srgb_white[3]);

struct wlr_scene_output_state_options {
  struct wlr_scene_timer* timer;

  /**
   * Make imports of the rendered output buffer expose an SDR capture view
   * when an output color transform is active.
   */
  bool capture_sdr;

  /**
   * Color transform to apply before the output's color transform. Cannot be
   * used when the output has a non-NULL image description set.
   */
  struct wlr_color_transform* color_transform;

  /**
   * Allows use of a custom swapchain. This can be useful when trying out an
   * output configuration. The swapchain dimensions must match the respective
   * wlr_output_state or output size if not specified.
   */
  struct wlr_swapchain* swapchain;

  /**
   * A screencopy or image-copy client will read this frame. With a visible
   * in-place effect excluded from captures, the scene composes an unfiltered
   * frame for it.
   */
  bool effect_capture_pending;

  // Compose captures from an independent draw list that omits capture-excluded nodes.
  bool capture_exclusion;

  // With scene blur enabled, keep aging scratch buffers but evict only to meet the idle memory budget.
  bool defer_scratch_retirement;

  // Failed animation capture/composition must reject the whole output state.
  bool require_animation_success;
  // Participating roots supply the workspace isolation identities and transition slot.
  // Render each complete output scene, then composite the pair once.
  struct wlr_scene_node *workspace_from, *workspace_to;
};

/**
 * Returns true if scene wants to render a new frame. False, if no new frame
 * is needed and an output commit can be skipped for the current frame.
 */
bool wlr_scene_output_needs_frame(struct wlr_scene_output* scene_output);

/** Scene work pending independently of an output request such as a hardware cursor move. */
bool wlr_scene_output_needs_redraw(struct wlr_scene_output* scene_output);

/** Damage a box in wlr_output.events.damage coordinates. */
void wlr_scene_output_damage_box(struct wlr_scene_output* scene_output, const struct wlr_box* box);

/**
 * Render and commit an output.
 */
bool wlr_scene_output_commit(
    struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options
);

/**
 * Render and populate given output state.
 */
bool wlr_scene_output_build_state(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options
);

/**
 * Retrieve the duration in nanoseconds between the last wlr_scene_output_commit() call and the end
 * of its operations, including those on the GPU that may have finished after the call returned.
 *
 * Returns -1 if the duration is unavailable.
 */
int64_t wlr_scene_timer_get_duration_ns(struct wlr_scene_timer* timer);
void wlr_scene_timer_finish(struct wlr_scene_timer* timer);

/**
 * Call wlr_surface_send_frame_done() on all surfaces in the scene rendered by
 * wlr_scene_output_commit() for which wlr_scene_surface.primary_output
 * matches the given scene_output.
 */
void wlr_scene_output_send_frame_done(struct wlr_scene_output* scene_output, struct timespec* now);
/**
 * Call `iterator` on each buffer in the scene-graph visible on the output,
 * with the buffer's position in layout coordinates. The function is called
 * from root to leaves (in rendering order).
 */
void wlr_scene_output_for_each_buffer(
    struct wlr_scene_output* scene_output, wlr_scene_buffer_iterator_func_t iterator, void* user_data
);
/**
 * Get a scene-graph output from a struct wlr_output.
 *
 * If the output hasn't been added to the scene-graph, returns NULL.
 */
struct wlr_scene_output* wlr_scene_get_scene_output(struct wlr_scene* scene, struct wlr_output* output);

/**
 * Attach an output layout to a scene.
 *
 * The resulting scene output layout allows to synchronize the positions of scene
 * outputs with the positions of corresponding layout outputs.
 *
 * It is automatically destroyed when the scene or the output layout is destroyed.
 */
struct wlr_scene_output_layout*
wlr_scene_attach_output_layout(struct wlr_scene* scene, struct wlr_output_layout* output_layout);

/**
 * Add an output to the scene output layout.
 *
 * When the layout output is repositioned, the scene output will be repositioned
 * accordingly.
 */
void wlr_scene_output_layout_add_output(
    struct wlr_scene_output_layout* sol, struct wlr_output_layout_output* lo, struct wlr_scene_output* so
);

/**
 * Add a node displaying a surface and all of its sub-surfaces to the
 * scene-graph.
 */
struct wlr_scene_tree* wlr_scene_subsurface_tree_create(struct wlr_scene_tree* parent, struct wlr_surface* surface);

/**
 * Sets a cropping region for any subsurface trees that are children of this
 * scene node. The clip coordinate space will be that of the root surface of
 * the subsurface tree, in scene units (see
 * wlr_scene_subsurface_tree_set_scale()).
 *
 * A NULL or empty clip will disable clipping
 */
void wlr_scene_subsurface_tree_set_clip(struct wlr_scene_node* node, const struct wlr_box* clip);

/**
 * Sets how many surface-local units make up one scene unit, for every surface
 * in the subsurface trees under this scene node. Such a surface is shown at
 * 1/scale of its surface size: Xwayland, for one, can draw at an output's
 * physical resolution. Clip boxes stay in scene units, and wlr_scene_node_at()
 * reports surface-local coordinates. The default is 1.
 */
void wlr_scene_subsurface_tree_set_scale(struct wlr_scene_node* node, double scale);

/**
 * Gets the size a scene surface is shown at, in scene units: its surface size
 * divided by its scale (see wlr_scene_subsurface_tree_set_scale()).
 */
void wlr_scene_surface_get_size(const struct wlr_scene_surface* surface, int* width, int* height);

/**
 * Gets the clip box of a scene surface, in scene units (see
 * wlr_scene_subsurface_tree_set_clip()). An empty box means the surface is not
 * clipped. A clipped surface's buffer is placed at the clip origin, so this is
 * the offset from the buffer's position back to the surface origin.
 */
void wlr_scene_surface_get_clip(const struct wlr_scene_surface* surface, struct wlr_box* clip);

/**
 * Add a node displaying an xdg_surface and all of its sub-surfaces to the
 * scene-graph.
 *
 * The origin of the returned scene-graph node will match the top-left corner
 * of the xdg_surface window geometry.
 */
struct wlr_scene_tree* wlr_scene_xdg_surface_create(struct wlr_scene_tree* parent, struct wlr_xdg_surface* xdg_surface);

/**
 * Add a node displaying a layer_surface_v1 and all of its sub-surfaces to the
 * scene-graph.
 *
 * The origin of the returned scene-graph node will match the top-left corner
 * of the layer surface.
 */
struct wlr_scene_layer_surface_v1*
wlr_scene_layer_surface_v1_create(struct wlr_scene_tree* parent, struct wlr_layer_surface_v1* layer_surface);

/**
 * Configure a layer_surface_v1, position its scene node in accordance to its
 * current state, and update the remaining usable area.
 *
 * full_area represents the entire area that may be used by the layer surface
 * if its exclusive_zone is -1, and is usually the output dimensions.
 * usable_area represents what remains of full_area that can be used if
 * exclusive_zone is >= 0. usable_area is updated if the surface has a positive
 * exclusive_zone, so that it can be used for the next layer surface.
 */
void wlr_scene_layer_surface_v1_configure(
    struct wlr_scene_layer_surface_v1* scene_layer_surface, const struct wlr_box* full_area, struct wlr_box* usable_area
);

/**
 * Add a node displaying a drag icon and all its sub-surfaces to the
 * scene-graph.
 */
struct wlr_scene_tree* wlr_scene_drag_icon_create(struct wlr_scene_tree* parent, struct wlr_drag_icon* drag_icon);

#endif
