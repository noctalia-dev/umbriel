#pragma once

#include <span>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_tree;

namespace umbriel {

  // Configures every layer surface under one output's layer trees, indexed by layer-shell layer, against `area`.
  // Returns what their exclusive zones leave of it.
  wlr_box arrangeLayerSurfaces(std::span<wlr_scene_tree* const> layers, const wlr_box& area);

} // namespace umbriel
