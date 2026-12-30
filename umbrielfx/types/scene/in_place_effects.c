#include "types/scene/in_place_effects.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/effect_damage.h"
#include "types/scene/effects.h"
#include "types/scene/presentation.h"
#include "types/scene/render_animation.h"
#include "types/scene/workspace_render.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"

#include <wlr/util/transform.h>

// The in-place mask's corner radii: a rect's or buffer's own, or a tree's
// first enabled buffer (the toplevel surface). When that buffer has a corner
// box (its content inside client-side margins), `box` receives it in layout
// coordinates; otherwise it receives the node's own rectangle. Return its owner
// so the mask includes corrections below the animated tree.
static struct wlr_scene_node*
in_place_shape(struct wlr_scene_node* node, int lx, int ly, float corners[4], struct wlr_box* box) {
  *box = (struct wlr_box){0};
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    struct wlr_scene_node* surface = NULL;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      if (child->enabled && child->type == WLR_SCENE_NODE_BUFFER) {
        surface = child;
        break;
      }
    }
    if (surface == NULL) {
      return NULL;
    }
    node = surface;
    lx += surface->x;
    ly += surface->y;
  }
  const struct fx_corner_radii* radii = NULL;
  if (node->type == WLR_SCENE_NODE_RECT) {
    radii = &wlr_scene_rect_from_node(node)->corners;
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
    radii = &buffer->corners;
    if (!wlr_box_empty(&buffer->corner_box)) {
      *box = buffer->corner_box;
      box->x += lx;
      box->y += ly;
    }
  }
  if (radii == NULL) {
    return NULL;
  }
  if (wlr_box_empty(box)) {
    *box = (struct wlr_box){.x = lx, .y = ly};
    scene_node_get_size(node, &box->width, &box->height);
  }
  corners[0] = radii->top_left;
  corners[1] = radii->top_right;
  corners[2] = radii->bottom_right;
  corners[3] = radii->bottom_left;
  return node;
}

void render_in_place_slots(
    const struct animated_subtree* subtree, const struct render_data* data, const struct wlr_box* box,
    const struct wlr_box* logical_box, const pixman_region32_t* clip
) {
  struct scene_animation* animation = subtree->animation;
  if ((data->effect_capture && !data->include_capture_effects) || !animation->in_place) {
    return;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  float corners[4];
  const float* corner_radius = NULL;
  struct wlr_box shape_box = *box;
  struct wlr_box shape_logical = *logical_box;
  bool shape_known = false;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    struct fx_effect_shader* shader = animation->shaders[slot];
    if (!fx_slot_in_place(slot)
        || shader == NULL
        || shader->kind == FX_EFFECT_BACKDROP
        || shader->renderer != pass->buffer->renderer) {
      continue;
    }
    if (!shape_known) {
      struct wlr_box corner_box;
      struct wlr_scene_node* shape_node = in_place_shape(animation->node, subtree->x, subtree->y, corners, &corner_box);
      corner_radius = shape_node != NULL ? corners : NULL;
      if (shape_node != NULL) {
        struct wlr_box physical_corner = corner_box;
        physical_corner.x -= data->logical.x;
        physical_corner.y -= data->logical.y;
        transform_node_box(&physical_corner, data, shape_node);
        scene_presentation_exact_bounds(shape_node, &corner_box);
        corner_box.x -= data->logical.x;
        corner_box.y -= data->logical.y;
        // The node bounds can cut edges off the corner box (a client buffer lagging a resize);
        // the scene draws those edges square, so zero the radius of every corner they touch.
        if (corner_radius != NULL) {
          if (corner_box.x < logical_box->x) {
            corners[0] = corners[3] = 0;
          }
          if (corner_box.y < logical_box->y) {
            corners[0] = corners[1] = 0;
          }
          if (corner_box.x + corner_box.width > logical_box->x + logical_box->width) {
            corners[1] = corners[2] = 0;
          }
          if (corner_box.y + corner_box.height > logical_box->y + logical_box->height) {
            corners[2] = corners[3] = 0;
          }
        }
        if (!wlr_box_intersection(&shape_logical, &corner_box, logical_box)) {
          return;
        }
        if (!wlr_box_intersection(&shape_box, &physical_corner, box)) {
          return;
        }
      }
      if (!region_touches_box(clip, &shape_box)) {
        return;
      }
      // Conservative logical bounds can have a different aspect ratio from the
      // raster rectangle. Express the mask in physical pixels on both axes.
      shape_logical.width = shape_box.width;
      shape_logical.height = shape_box.height;
      wlr_output_transform_coords(data->transform, &shape_logical.width, &shape_logical.height);
      if (corner_radius != NULL) {
        for (unsigned corner = 0; corner < 4; ++corner) {
          corners[corner] *= data->scale;
        }
      }
      shape_known = true;
    }
    struct fx_animation_parameters parameters = animation->parameters[slot];
    parameters.scale = (parameters.scale > 0.0F ? parameters.scale : 1.0F) * data->scale;
    const struct fx_effect_composite composite = {
        .shader = shader,
        .parameters = &parameters,
        .audio = data->audio,
        .box = shape_box,
        .logical_box = shape_logical,
        .transform = data->transform,
        .expand = 0,
        .capture_clip = clip,
        .output_clip = clip,
        .history = &animation->histories[slot],
        .output = data->output->output,
        .update_history =
            !data->shadow_capture && data->backdrop_group == NULL && !workspace_repeated(animation->node, data),
        .role = data->effect_capture ? 1 : 0,
        .corner_radius = corner_radius,
    };
    fx_render_pass_effect_in_place(pass, &composite);
  }
}
