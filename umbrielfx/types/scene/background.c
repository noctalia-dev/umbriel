#include "types/scene/background.h"

#include "types/scene/buffer_color.h"
#include "types/scene/presentation.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/background.h"

#include <string.h>
#include <wlr/types/wlr_buffer.h>

void wlr_scene_set_background_color(struct wlr_scene* scene, const float color[static 4]) {
  if (memcmp(scene->background_color, color, sizeof(scene->background_color)) == 0) {
    return;
  }

  memcpy(scene->background_color, color, sizeof(scene->background_color));

  // The color decides both what the clear paints and which rects leave the
  // render list, so every output's whole surface is stale.
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) { scene_output_damage_whole(scene_output); }
}

void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
) {
  wlr_render_pass_add_rect(
      render_pass,
      &(struct wlr_render_rect_options){
          .box = {.width = buffer->width, .height = buffer->height},
          .color =
              {
                  .r = scene->background_color[0],
                  .g = scene->background_color[1],
                  .b = scene->background_color[2],
                  .a = scene->background_color[3],
              },
          .blend_mode = blend_mode,
          .clip = clip,
      }
  );
}

static bool scene_buffer_matches_background(struct wlr_scene_buffer* scene_buffer, const float background[static 4]) {
  if (!scene_buffer->is_single_pixel_buffer
      || scene_buffer->transfer_function != 0
      || scene_buffer_has_custom_color(scene_buffer)
      || scene_buffer->opacity != 1.0
      || !fx_corner_radii_is_empty(&scene_buffer->corners)) {
    return false;
  }
  for (size_t i = 0; i < 4; i++) {
    float component = (float)scene_buffer->single_pixel_buffer_color[i] / (float)UINT32_MAX;
    if (component != background[i]) {
      return false;
    }
  }
  return true;
}

static bool scene_rect_matches_background(struct wlr_scene_rect* scene_rect, const float background[static 4]) {
  return background[3] == 1.f
      && memcmp(scene_rect->color, background, sizeof(scene_rect->color)) == 0
      && fx_corner_radii_is_empty(&scene_rect->corners)
      && fx_corner_radii_is_empty(&scene_rect->clipped_region.corners)
      && wlr_box_empty(&scene_rect->clipped_region.area);
}

bool scene_node_matches_background(struct wlr_scene_node* node, const float background[static 4]) {
  bool matches = false;
  if (node->type == WLR_SCENE_NODE_RECT) {
    matches = scene_rect_matches_background(wlr_scene_rect_from_node(node), background);
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    matches = scene_buffer_matches_background(wlr_scene_buffer_from_node(node), background);
  }
  // Conservative fractional occlusion leaves lower nodes drawing at the edges,
  // so a clear at the beginning of the pass cannot replace this node there.
  return matches && !scene_presentation_transform(node).active;
}
