#ifndef TYPES_SCENE_CAPTURE_POLICY_H
#define TYPES_SCENE_CAPTURE_POLICY_H

#include "umbrielfx/types/wlr_scene.h"

struct capture_exclusion {
  struct wlr_addon addon;
  struct wlr_scene_node* node;
  struct capture_policy* policy;
  struct wl_list link;
};

void capture_policy_reparent(struct wlr_scene_node* node, struct wlr_scene* from, struct wlr_scene* to);

#endif
