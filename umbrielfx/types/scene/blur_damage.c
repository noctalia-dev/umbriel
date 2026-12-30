#include "types/scene/blur_damage.h"

#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/capture_box.h"
#include "types/scene/clip.h"
#include "types/scene/effect_damage.h"
#include "types/scene/effects.h"
#include "types/scene/live_blur_cache.h"
#include "types/scene/presentation.h"
#include "types/scene/render_fx_nodes.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/scene/clip.h"
#include "umbrielfx/types/wlr_scene.h"

#include <math.h>
#include <pixman.h>
#include <sys/param.h>
#include <wlr/util/region.h>

bool scene_blur_node_effective(
    struct wlr_scene* scene, const struct wlr_scene_blur* blur, struct blur_data* effective
) {
  if (blur->alpha <= 0.0f
      || blur->strength <= 0.0f
      || (blur->has_shell_material && (!blur->shell.blur || blur->shell.tint[3] >= 1.0f))) {
    return false;
  }
  struct blur_data data =
      blur->strength < 1.0f ? blur_data_apply_strength(&scene->blur_data, blur->strength) : scene->blur_data;
  if (!is_scene_blur_enabled(&data)) {
    return false;
  }
  if (effective != NULL) {
    *effective = data;
  }
  return true;
}

struct scene_blur_usage scene_entries_classify_blur(
    struct wlr_scene* scene, const struct scene_effects* effects, const struct render_list_entry* entries, int count
) {
  struct scene_blur_usage usage = {0};
  const bool blur_enabled = is_scene_blur_enabled(&scene->blur_data);
  const bool backdrops = effects != NULL && effects->backdrop > 0;
  if (!blur_enabled && !backdrops) {
    return usage;
  }
  for (int i = 0; i < count; ++i) {
    struct wlr_scene_node* node = entries[i].node;
    // A backdrop program reads the live composition under its node.
    if (backdrops && node->type == WLR_SCENE_NODE_BLUR && scene_backdrop_animation(effects, node) != NULL) {
      usage.has_consumer = true;
      usage.has_live_consumer = true;
      continue;
    }
    if (!blur_enabled) {
      continue;
    }
    if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      usage.has_optimized_marker = true;
      if (wlr_scene_optimized_blur_from_node(node)->dirty) {
        usage.has_dirty_optimized_marker = true;
      }
      continue;
    }
    if (node->type != WLR_SCENE_NODE_BLUR) {
      continue;
    }
    const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    if (!scene_blur_node_effective(scene, blur, NULL)) {
      continue;
    }
    usage.has_consumer = true;
    if (!blur->should_only_blur_bottom_layer || node_in_drag_animation(node)) {
      usage.has_live_consumer = true;
    }
    if (blur->should_only_blur_bottom_layer) {
      usage.has_optimized_consumer = true;
      if (blur->strength < 1.0f) {
        usage.has_partial_optimized = true;
      }
    }
  }
  return usage;
}

// The visible pixels of a blur node (buffer coordinates) whose samples reach the damage.
static void blur_region_reaching_damage(
    pixman_region32_t* intersection, struct wlr_scene_node* node, int sample_size, struct render_data* render_data,
    const pixman_region32_t* original_damage
) {
  pixman_region32_t node_visible_region;
  pixman_region32_init(&node_visible_region);
  pixman_region32_copy(&node_visible_region, &node->visible);
  pixman_region32_translate(&node_visible_region, -render_data->output->x, -render_data->output->y);
  // The same pixels the node draws: rounded outward, then narrowed to its clip region.
  logical_to_buffer_coords(&node_visible_region, render_data, true);
  int x, y;
  if (node->type == WLR_SCENE_NODE_BLUR && wlr_scene_node_coords(node, &x, &y)) {
    scene_blur_clip_to_drawn(
        node, render_data, x - render_data->logical.x, y - render_data->logical.y, &node_visible_region
    );
  }

  pixman_region32_t expanded_damage;
  pixman_region32_init(&expanded_damage);
  wlr_region_expand(&expanded_damage, original_damage, sample_size);

  struct wlr_output* output = render_data->output->output;
  if (pixman_region32_intersect(intersection, &expanded_damage, &node_visible_region)) {
    pixman_region32_intersect_rect(intersection, intersection, 0, 0, output->width, output->height);
  }
  pixman_region32_fini(&expanded_damage);
  pixman_region32_fini(&node_visible_region);
}

static bool apply_blur_region(
    struct wlr_scene_node* node, int sample_size, struct render_data* render_data,
    struct wlr_output_state* output_state, const pixman_region32_t* original_damage,
    pixman_region32_t* blur_padding_region
) {
  pixman_region32_t intersection;
  pixman_region32_init(&intersection);
  blur_region_reaching_damage(&intersection, node, sample_size, render_data, original_damage);
  struct wlr_output* output = render_data->output->output;

  const bool touched = !pixman_region32_empty(&intersection);
  if (touched) {
    if (blur_padding_region == NULL) {
      // Dirty optimized blur only needs the backdrop redrawn under its damaged region.
      wlr_region_expand(&intersection, &intersection, sample_size);
      pixman_region32_intersect_rect(&intersection, &intersection, 0, 0, output->width, output->height);
    }
    // Expand the render damage to re-render surrounding blur nodes, and make
    // sure the backend knows about the new damage.
    pixman_region32_union(&render_data->damage, &render_data->damage, &intersection);
    output_state->committed |= WLR_OUTPUT_STATE_DAMAGE;
    pixman_region32_union(&output_state->damage, &output_state->damage, &intersection);
    if (blur_padding_region != NULL) {
      // Expand it once more to get the blur padding region
      // which is key for artifact removal :)
      wlr_region_expand(&intersection, &intersection, sample_size);
      // Don't re-add already added rectangles
      pixman_region32_subtract(&intersection, &intersection, blur_padding_region);
      pixman_region32_union(blur_padding_region, blur_padding_region, &intersection);
    }
  }

  pixman_region32_fini(&intersection);
  return touched;
}

// A live blur node whose kept blur still covers every pixel the damage reaches needs no new blur: the frame
// redraws those pixels, but grows no padding around them, since nothing is blurred from a partial backdrop.
static bool reuse_live_blur(
    struct wlr_scene_node* node, int index, const struct blur_data* blur_data, struct render_data* data,
    struct wlr_output_state* output_state, const struct fx_gles_render_pass* fx_pass,
    const struct fx_offscreen_buffers* fbos, pixman_region32_t* original_damage
) {
  struct live_blur_cache_entry* entry = scene_live_blur_cache_entry(data, wlr_scene_blur_from_node(node), blur_data);
  if (entry == NULL) {
    return false;
  }
  entry->reuse = false;
  if (pixman_region32_empty(&entry->valid)) {
    return false;
  }
  const int sample_size = blur_data_calc_size((struct blur_data*)blur_data);
  bool reuse = fx_render_pass_live_blur_level_ready(fx_pass, fbos, entry->generation);
  if (reuse) {
    reuse = !scene_live_blur_cache_covered(data, index, &entry->valid);
  }
  if (!reuse) {
    pixman_region32_clear(&entry->valid);
    return false;
  }

  pixman_region32_t intersection;
  pixman_region32_init(&intersection);
  blur_region_reaching_damage(&intersection, node, sample_size, data, original_damage);
  pixman_region32_t missing;
  pixman_region32_init(&missing);
  pixman_region32_subtract(&missing, &intersection, &entry->valid);
  reuse = pixman_region32_not_empty(&intersection) && pixman_region32_empty(&missing);
  pixman_region32_fini(&missing);
  if (reuse) {
    pixman_region32_union(&data->damage, &data->damage, &intersection);
    output_state->committed |= WLR_OUTPUT_STATE_DAMAGE;
    pixman_region32_union(&output_state->damage, &output_state->damage, &intersection);
    // Without padding around these pixels, a blur above that samples less far must plan its own.
    pixman_region32_union(original_damage, original_damage, &intersection);
    entry->reuse = true;
  }
  pixman_region32_fini(&intersection);
  return reuse;
}

// Adds to `damage` the pixels that the frame redraws in nodes planned to reuse kept blur, but that they did not keep:
// the padding of blur nodes above can reach such pixels, and those nodes sample them. Returns whether there are any.
static bool damage_unkept_padding(
    struct render_data* data, const pixman_region32_t* blur_padding_region, pixman_region32_t* damage
) {
  bool grew = false;
  pixman_region32_t redrawn;
  pixman_region32_init(&redrawn);
  for (int i = 0; i < data->entry_count; i++) {
    struct wlr_scene_node* node = data->entries[i].node;
    struct live_blur_cache_entry* entry =
        node->type == WLR_SCENE_NODE_BLUR ? scene_live_blur_cache_reused(data, wlr_scene_blur_from_node(node)) : NULL;
    if (entry == NULL) {
      continue;
    }
    pixman_region32_union(&redrawn, &data->damage, blur_padding_region);
    blur_region_reaching_damage(&redrawn, node, 0, data, &redrawn);
    pixman_region32_subtract(&redrawn, &redrawn, &entry->valid);
    if (pixman_region32_not_empty(&redrawn)) {
      pixman_region32_union(damage, damage, &redrawn);
      grew = true;
    }
  }
  pixman_region32_fini(&redrawn);
  return grew;
}

bool blur_samples_composition(
    struct wlr_scene_output* scene_output, struct wlr_buffer* buffer, const struct scene_blur_usage* usage, bool linear,
    bool reads_composition
) {
  if (usage->has_live_consumer) {
    return true;
  }
  if (!usage->has_optimized_marker && !usage->has_optimized_consumer) {
    return false;
  }
  if (usage->has_dirty_optimized_marker && usage->has_optimized_consumer) {
    return true;
  }
  return linear
      || reads_composition
      || !fx_renderer_sdr_direct_matches_composition(buffer)
      || (usage->has_optimized_consumer
          && !fx_renderer_optimized_blur_ready(scene_output->output, buffer, usage->has_partial_optimized));
}

// Whether the blur draws into a capture instead of the output's own buffer.
static bool blur_node_in_suboutput_capture(
    struct wlr_scene_node* node, const struct render_data* data, const struct fx_gles_render_pass* pass
) {
  if (data->effects == NULL) {
    return false;
  }
  for (struct wlr_scene_node* cur = node->parent != NULL ? &node->parent->node : NULL; cur != NULL;
       cur = cur->parent != NULL ? &cur->parent->node : NULL) {
    const struct scene_animation* anc = scene_animation_get(cur);
    if (anc == NULL) {
      continue;
    }
    if (anc->isolation_group != NULL) {
      return true;
    }
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      const struct fx_effect_shader* shader = anc->shaders[slot];
      if (shader != NULL && shader->renderer == pass->buffer->renderer && !fx_slot_in_place(slot)) {
        return true;
      }
    }
  }
  return false;
}

// A bottom-layer blur skips live drawing and saved-pixel compensation only when the
// optimized cache matches the active target (and its unblurred copy exists for partial strength).
static bool blur_defers_to_optimized(
    struct wlr_scene_blur* blur, const struct render_data* data, const struct fx_gles_render_pass* pass,
    bool optimized_ready, bool optimized_no_blur_ready
) {
  if (!blur->should_only_blur_bottom_layer || !optimized_ready) {
    return false;
  }
  if (blur->strength < 1.0f && !optimized_no_blur_ready) {
    return false;
  }
  return !blur_node_in_suboutput_capture(&blur->node, data, pass);
}

static bool scene_blur_is_live(
    struct wlr_scene* scene, struct wlr_scene_node* node, const struct render_data* data,
    const struct fx_gles_render_pass* pass, bool optimized_ready, bool optimized_no_blur_ready,
    struct blur_data* effective, bool* used_optimized
) {
  struct wlr_scene_blur* blur_node = wlr_scene_blur_from_node(node);
  if (!scene_blur_node_effective(scene, blur_node, effective)) {
    return false;
  }
  if (blur_defers_to_optimized(blur_node, data, pass, optimized_ready, optimized_no_blur_ready)) {
    if (used_optimized != NULL) {
      *used_optimized = true;
    }
    return false;
  }
  return true;
}

// Grows the frame damage for blur: a full repaint the pass needs, a rebuilt optimized blur, and the padding around
// live blur nodes whose samples reach damaged pixels. Returns whether the padding pixels must be saved and restored.
bool scene_output_prepare_blur_damage(
    struct render_data* data, struct wlr_output_state* state, const struct scene_blur_usage* blur_usage,
    struct fx_offscreen_buffers* fbos, const struct wlr_box* rebuild_box
) {
  struct wlr_scene_output* scene_output = data->output;
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  const struct wlr_buffer* buffer = fx_pass->output_buffer->buffer;
  struct wlr_output* output = scene_output->output;
  const bool track_blur_damage = blur_usage->has_consumer;
  pixman_region32_t original_damage;
  if (track_blur_damage) {
    pixman_region32_init(&original_damage);
    pixman_region32_copy(&original_damage, &data->damage);
  }
  if (fx_pass->needs_full_damage) {
    pixman_region32_t full_damage;
    pixman_region32_init_rect(&full_damage, 0, 0, buffer->width, buffer->height);
    pixman_region32_union(&data->damage, &data->damage, &full_damage);
    if (track_blur_damage) {
      pixman_region32_copy(&original_damage, &data->damage);
    }
    wlr_output_state_set_damage(state, &full_damage);
    pixman_region32_fini(&full_damage);
  } else if (rebuild_box != NULL) {
    pixman_region32_t opt_damage;
    pixman_region32_init_rect(
        &opt_damage, rebuild_box->x - scene_output->x, rebuild_box->y - scene_output->y, rebuild_box->width,
        rebuild_box->height
    );
    logical_to_buffer_coords(&opt_damage, data, true);
    pixman_region32_intersect_rect(&opt_damage, &opt_damage, 0, 0, buffer->width, buffer->height);
    pixman_region32_union(&data->damage, &data->damage, &opt_damage);
    pixman_region32_fini(&opt_damage);
  }
  bool should_compensate_blur = false;
  bool optimized_ready = blur_usage->has_optimized_consumer && fx_render_pass_has_usable_optimized_blur(fx_pass, fbos);
  bool optimized_no_blur_ready = optimized_ready && fbos != NULL && fbos->optimized_no_blur_buffer != NULL;
  if (track_blur_damage && pixman_region32_not_empty(&data->damage)) {
    // Blur artifact prevention
    // Note: Supports individual blur node blur_data
    // Only compensate for blur artifacts when the damage doesn't span
    // the whole output
    const pixman_box32_t output_box = {
        .x1 = 0,
        .y1 = 0,
        .x2 = buffer->width,
        .y2 = buffer->height,
    };
    const bool full_damage = pixman_region32_contains_rectangle(&original_damage, &output_box) == PIXMAN_REGION_IN;
    if (full_damage) {
      // Whole-output damage may come from changes nothing attributes to a node.
      scene_live_blur_cache_reset(scene_output);
    }

    // The extra region we copy and paste onto the framebuffer after render
    // for artifact removal
    pixman_region32_t blur_padding_region;
    pixman_region32_init(&blur_padding_region);

    // Check if the original damage expanded by the to-be-rendered blur
    // nodes sampling size intersects with said nodes visible region. The
    // intersection gets expanded once more which becomes the region to be
    // copied before render and pasted onto the framebuffer after render
    // (the region where artifacts will be visible). This method fixes blur
    // nodes not updating properly when nearby, non-blurred nodes get
    // damaged while avoiding to re-render the whole nodes blur region. It
    // also allows for node-individual blur_data if needed in the future.
    // When that makes a reused blur miss pixels, they count as damage and all nodes are planned again: the node then
    // blurs, and the nodes above it need padding around what it adds.
    do {
      for (int i = data->entry_count - 1; i >= 0; i--) {
        struct render_list_entry* entry = &data->entries[i];
        struct wlr_scene_node* node = entry->node;
        if (node->type != WLR_SCENE_NODE_OPTIMIZED_BLUR && node->type != WLR_SCENE_NODE_BLUR) {
          continue;
        }
        struct blur_data blur_data = scene_output->scene->blur_data;
        if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
          const struct wlr_scene_optimized_blur* optimized_node = wlr_scene_optimized_blur_from_node(node);
          if (!blur_usage->has_optimized_consumer || !optimized_node->dirty || !is_scene_blur_enabled(&blur_data)) {
            continue;
          }
          bool opt_touched = full_damage;
          if (!opt_touched) {
            opt_touched = apply_blur_region(node, blur_data_calc_size(&blur_data), data, state, &original_damage, NULL);
            opt_touched |= rebuild_box != NULL;
          }
          if (opt_touched) {
            fx_pass->has_blur = true;
            optimized_ready = true;
            optimized_no_blur_ready |= blur_usage->has_partial_optimized;
          }
          continue;
        }
        struct scene_animation* backdrop = scene_backdrop_animation(data->effects, node);
        if (backdrop != NULL) {
          fx_pass->has_blur = true;
          const int support = fx_effect_shader_backdrop_support(backdrop->shaders[FX_SLOT_WINDOW], data->scale);
          if (!full_damage && support > 0 && blur_usage->samples_composition) {
            should_compensate_blur |=
                apply_blur_region(node, support, data, state, &original_damage, &blur_padding_region);
          }
          continue;
        }
        bool used_optimized = false;
        if (!scene_blur_is_live(
                scene_output->scene, node, data, fx_pass, optimized_ready, optimized_no_blur_ready, &blur_data,
                &used_optimized
            )) {
          fx_pass->has_blur |= used_optimized;
          continue;
        }

        if (!blur_usage->samples_composition) {
          fx_pass->has_blur = true;
          continue;
        }

        // End early. No need to compensate for blur if the whole output
        // is damaged anyway, but still make sure to let the renderer know that
        // there's blur nodes to render.
        if (full_damage) {
          should_compensate_blur = false;
          fx_pass->has_blur = true;
          break;
        }

        if (reuse_live_blur(node, i, &blur_data, data, state, fx_pass, fbos, &original_damage)) {
          fx_pass->has_blur = true;
          continue;
        }
        if (apply_blur_region(
                node, blur_data_calc_size(&blur_data), data, state, &original_damage, &blur_padding_region
            )) {
          should_compensate_blur = true;
          fx_pass->has_blur = true;
        }
      }
    } while (damage_unkept_padding(data, &blur_padding_region, &original_damage));

    // Expand the damage to compensate for blur
    if (should_compensate_blur) {
      // Compute the padding pixels around the blur where artifacts will be drawn
      pixman_region32_subtract(&fx_pass->blur_padding_region, &blur_padding_region, &data->damage);
      // Make sure that the padding and damage doesn't exceed the output bounds
      pixman_region32_intersect_rect(
          &fx_pass->blur_padding_region, &fx_pass->blur_padding_region, 0, 0, output->width, output->height
      );

      // Combine with the render damage (we need to redraw the padding area as well)
      pixman_region32_union(&data->damage, &data->damage, &fx_pass->blur_padding_region);
      pixman_region32_intersect_rect(&data->damage, &data->damage, 0, 0, output->width, output->height);
    }

    pixman_region32_fini(&blur_padding_region);
  }
  if (track_blur_damage) {
    pixman_region32_fini(&original_damage);
  }
  return should_compensate_blur;
}

// Marks overlapping optimized-blur nodes dirty; emit_damage == false skips
// disabled subtrees and sets blur->dirty without emitting output damage.
bool scene_output_mark_optimized_blur_dirty(
    const struct wlr_box* output_box, struct wlr_scene_node* node, bool emit_damage, struct wlr_box* dirty_bounds
) {
  if (!emit_damage && !node->enabled) {
    return false;
  }
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    struct wlr_scene_optimized_blur* blur = wlr_scene_optimized_blur_from_node(node);
    struct wlr_box bounds = {.width = blur->width, .height = blur->height};
    struct wlr_box overlap;
    if (wlr_scene_node_coords(node, &bounds.x, &bounds.y) && wlr_box_intersection(&overlap, &bounds, output_box)) {
      if (emit_damage) {
        wlr_scene_optimized_blur_mark_dirty(blur);
      } else {
        blur->dirty = true;
      }
      if (dirty_bounds != NULL) {
        *dirty_bounds = box_union(*dirty_bounds, overlap);
      }
      return true;
    }
    return false;
  }
  bool marked = false;
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    struct wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
    wl_list_for_each(child, &tree->children, link) {
      marked |= scene_output_mark_optimized_blur_dirty(output_box, child, emit_damage, dirty_bounds);
    }
  }
  return marked;
}

bool scene_output_revive_optimized_blur(
    const struct render_data* data, const struct fx_offscreen_buffers* fbos, const struct scene_blur_usage* usage,
    struct wlr_box* rebuild_box
) {
  *rebuild_box = (struct wlr_box){0};
  const bool has_blur = fbos != NULL && fbos->optimized_blur_buffer != NULL && fbos->optimized_blur_valid;
  const bool has_no_blur = fbos != NULL && fbos->optimized_no_blur_buffer != NULL;
  struct wlr_scene* scene = data->output->scene;
  if (!usage->has_optimized_consumer
      || (has_blur && (!usage->has_partial_optimized || has_no_blur))
      || !scene_output_mark_optimized_blur_dirty(&data->logical, &scene->tree.node, false, rebuild_box)) {
    return false;
  }
  const int pad = data->scale > 0.0f ? (int)ceilf((float)blur_data_calc_size(&scene->blur_data) / data->scale) : 0;
  rebuild_box->x -= pad;
  rebuild_box->y -= pad;
  rebuild_box->width += 2 * pad;
  rebuild_box->height += 2 * pad;
  if (!wlr_box_intersection(rebuild_box, rebuild_box, &data->logical)) {
    *rebuild_box = data->logical;
  }
  pixman_region32_t logical_region;
  pixman_region32_init_rect(&logical_region, rebuild_box->x, rebuild_box->y, rebuild_box->width, rebuild_box->height);
  scene_update_region_collect(scene, &logical_region, NULL);
  pixman_region32_fini(&logical_region);
  return true;
}

// Whether the blur replaces every pixel well inside its box, whatever its window looks like.
static bool blur_entry_is_solid(const struct render_list_entry* entry, const struct render_data* data) {
  struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entry->node);
  const struct scene_presentation map = scene_presentation_transform(entry->node);
  return blur->should_only_blur_bottom_layer
      && blur->alpha >= 1.0f
      && blur->strength >= 1.0f
      && !blur->has_shell_material
      && (wlr_box_empty(&blur->clipped_region.area) || blur->clipped_region.inside)
      && wlr_scene_node_get_clip_region(entry->node) == NULL
      && scene_blur_region_source(blur) == NULL
      && map.scale_x == 1
      && map.scale_y == 1
      && !node_in_drag_animation(entry->node)
      && (data->effects == NULL || effect_over_node(entry->node) == NULL);
}

// Narrows `solid` to where a masked blur is certain to pass its mask.
static void blur_mask_solid_region(
    const struct render_list_entry* entry, const struct render_data* data, pixman_region32_t* solid
) {
  struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entry->node);
  struct wlr_scene_buffer* mask = wlr_scene_blur_get_transparency_mask_source(blur);
  if (mask == NULL || blur->ignore_alpha <= 0.0f) {
    return;
  }
  // The mask is collected from the blur's own window.
  const struct wlr_scene_tree* tree = mask->node.parent;
  while (tree != NULL && tree != entry->node->parent) {
    tree = tree->node.parent;
  }
  pixman_region32_t pass;
  pixman_region32_init(&pass);
  int x, y;
  if (tree != NULL && wlr_scene_node_coords(&mask->node, &x, &y)) {
    struct wlr_texture* tex = scene_buffer_get_texture(mask, data->output->output->renderer);
    if (tex != NULL) {
      scene_buffer_mask_pass_region(mask, tex, data, x, y, blur->ignore_alpha, &pass);
    }
  }
  pixman_region32_intersect(solid, solid, &pass);
  pixman_region32_fini(&pass);
}

const struct render_list_entry* scene_output_covered_bottom(
    const struct render_data* data, const struct scene_blur_usage* usage, const struct fx_gles_render_pass* pass,
    pixman_region32_t* covered
) {
  const struct wlr_scene* scene = data->output->scene;
  // HDR output only: on SDR output, workspace switches did not measurably save power.
  if (!data->hdr
      || !usage->has_optimized_consumer
      || !usage->has_optimized_marker
      || usage->has_dirty_optimized_marker
      || data->transient_effects
      || (data->effects != NULL && data->effects->backdrop > 0)
      || scene->background_color[3] < 1.0f
      || !fx_render_pass_has_usable_optimized_blur(pass, pass->fx_offscreen_buffers)) {
    return NULL;
  }
  pixman_region32_t live;
  pixman_region32_init(&live);
  if (data->effects != NULL) {
    // An in-place effect may sample any pixel of its box before a kept blur above it is drawn.
    struct scene_animation* animation;
    wl_list_for_each(animation, &data->effects->animations, link) {
      struct wlr_box box;
      if (animation->in_place && animation_effect_box(animation, data, &box)) {
        pixman_region32_union_rect(&live, &live, box.x, box.y, box.width, box.height);
      }
    }
  }
  const struct render_list_entry* marker = NULL;
  for (int i = 0; i < data->entry_count; i++) {
    const struct render_list_entry* entry = &data->entries[i];
    if (entry->node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      marker = entry;
      continue;
    }
    if (entry->node->type != WLR_SCENE_NODE_BLUR) {
      continue;
    }
    const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entry->node);
    struct blur_data effective;
    if (!scene_blur_node_effective(data->output->scene, blur, &effective)) {
      continue;
    }
    struct wlr_box box = {
        .x = entry->x - data->logical.x, .y = entry->y - data->logical.y, .width = blur->width, .height = blur->height
    };
    if (marker != NULL || !blur_entry_is_solid(entry, data)) {
      transform_node_box(&box, data, entry->node);
      const int reach = blur_data_calc_size(&effective) + 2;
      pixman_region32_union_rect(
          &live, &live, box.x - reach, box.y - reach, box.width + 2 * reach, box.height + 2 * reach
      );
      continue;
    }
    struct fx_corner_radii radii = blur->corners;
    if (blur->clipped_region.inside && !wlr_box_empty(&blur->clipped_region.area)) {
      const struct fx_corner_radii inner = blur->clipped_region.corners;
      radii = (struct fx_corner_radii){
          MAX(radii.top_left, inner.top_left), MAX(radii.top_right, inner.top_right),
          MAX(radii.bottom_right, inner.bottom_right), MAX(radii.bottom_left, inner.bottom_left)
      };
      struct wlr_box area = blur->clipped_region.area;
      area.x += box.x;
      area.y += box.y;
      if (!wlr_box_intersection(&box, &box, &area)) {
        continue;
      }
    }
    const int radius = MAX(MAX(radii.top_left, radii.top_right), MAX(radii.bottom_left, radii.bottom_right));
    const int corner = (int)ceilf(fx_smooth_corner_extent(radius, box.width, box.height) * data->scale);
    transform_node_box(&box, data, entry->node);
    // One pixel in, past antialiased and partially covered edges; the cross leaves the corners out.
    pixman_region32_t solid;
    pixman_region32_init(&solid);
    const int inset = 1 + corner;
    if (box.width > 2 && box.height > 2 * inset) {
      pixman_region32_union_rect(&solid, &solid, box.x + 1, box.y + inset, box.width - 2, box.height - 2 * inset);
    }
    if (box.height > 2 && box.width > 2 * inset) {
      pixman_region32_union_rect(&solid, &solid, box.x + inset, box.y + 1, box.width - 2 * inset, box.height - 2);
    }
    pixman_region32_t visible;
    pixman_region32_init(&visible);
    pixman_region32_copy(&visible, &entry->node->visible);
    pixman_region32_translate(&visible, -data->logical.x, -data->logical.y);
    logical_to_buffer_coords(&visible, data, false);
    if (scene_presentation_transform(entry->node).active) {
      // The visible region encloses a clip's fractional edge; the blur stops at the pixel that edge rounds to.
      scene_presentation_clip(entry->node, data, &visible);
    }
    pixman_region32_intersect(&solid, &solid, &visible);
    blur_mask_solid_region(entry, data, &solid);
    pixman_region32_union(covered, covered, &solid);
    pixman_region32_fini(&visible);
    pixman_region32_fini(&solid);
  }
  pixman_region32_subtract(covered, covered, &live);
  pixman_region32_fini(&live);
  return pixman_region32_not_empty(covered) ? marker : NULL;
}
