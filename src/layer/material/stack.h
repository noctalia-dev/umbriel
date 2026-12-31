#pragma once

#include "layer/material/material.h"
#include "layer/material/outline.h"

#include <span>
#include <vector>

namespace umbriel {
  class LayerSurface;
}

namespace umbriel::shellMaterial {
  class Protocol;
  class Region;
  class Surface;

  // The scene trees of one output's layers, indexed by zwlr_layer_shell_v1.layer. Their children are layer surfaces in
  // stacking order.
  using LayerTrees = std::span<wlr_scene_tree* const>;

  // A mapped layer surface with a material. Joining may merge two entries into the lower one, whose own node then draws
  // the material of the bar.
  struct Entry {
    wlr_scene_node* node;
    LayerSurface* layer;
    Surface* anchor;   // Draws the backing.
    Surface* source;   // Decides how it looks.
    Material material; // Output-local, with the configured shadow.
    Body body{};
    Entry* group{};
    bool absorbed{};
  };

  // The one surface whose frame an output draws and reserves space for.
  Surface* frameOwner(const Protocol& protocol, LayerTrees trees);

  // Appends the surfaces to draw, bottom first, and hides the backings of the others.
  void collectEntries(const Protocol& protocol, LayerTrees trees, std::vector<Entry>& entries);

  // Whether nothing between two siblings, `lower` and `upper`, touches `area`. `members` and surfaces that their client
  // cleared do not count.
  bool unobstructed(
      const Protocol& protocol, const wlr_scene_node* lower, const wlr_scene_node* upper, const Region& area,
      std::span<wlr_scene_node* const> members = {}
  );

} // namespace umbriel::shellMaterial
