#pragma once

#include "wlr.h"

#include <algorithm>
#include <cmath>

namespace umbriel {

  // Returns the node's presented layout origin (including ancestor fractional
  // transforms) and whether the node is enabled in the scene tree.
  inline bool sceneNodePresentationCoords(wlr_scene_node* node, double* lx, double* ly) {
    int x = 0;
    int y = 0;
    const bool enabled = wlr_scene_node_coords(node, &x, &y);
    const wlr_box origin{.x = x, .y = y, .width = 0, .height = 0};
    wlr_fbox presented{};
    wlr_scene_node_get_presentation_box(node, &origin, &presented);
    *lx = presented.x;
    *ly = presented.y;
    return enabled;
  }

  inline wlr_box roundedBox(const wlr_fbox& box) {
    return wlr_box{
        .x = static_cast<int>(std::lround(box.x)),
        .y = static_cast<int>(std::lround(box.y)),
        .width = std::max(0, static_cast<int>(std::lround(box.width))),
        .height = std::max(0, static_cast<int>(std::lround(box.height))),
    };
  }

} // namespace umbriel
