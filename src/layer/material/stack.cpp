#include "layer/material/stack.h"

#include "layer/layer_surface.h"
#include "layer/material/protocol.h"
#include "layer/material/region.h"
#include "layer/material/surface.h"

#include <algorithm>
#include <limits>
#include <ranges>

namespace umbriel::shellMaterial {
  namespace {
    LayerSurface* layerFor(const wlr_scene_node* node) {
      auto* tag = sceneNodeFrom(node->data);
      return tag != nullptr && tag->kind == SceneNodeKind::LayerSurface ? static_cast<LayerSurface*>(tag) : nullptr;
    }

    Surface* materialOf(const Protocol& protocol, const LayerSurface* layer) {
      return layer != nullptr ? protocol.find(layer->layerSurface()->surface) : nullptr;
    }

    // The committed material in output-local coordinates.
    Material placed(Surface& surface, const wlr_scene_node& node) {
      auto m = surface.current().material;
      resolveShadow(m);
      if (m.detached) {
        m.reveal = m.edge < 2 ? m.height + padding(m, m.shadow_y) : m.width + padding(m, m.shadow_x);
      }
      m.x += static_cast<float>(node.x);
      m.y += static_cast<float>(node.y);
      return m;
    }
  } // namespace

  Surface* frameOwner(const Protocol& protocol, LayerTrees trees) {
    Surface* owner = nullptr;
    float thickness = 0;
    for (auto* tree : trees | std::views::reverse) {
      wlr_scene_node* node;
      wl_list_for_each_reverse(node, &tree->children, link) {
        const auto* layer = layerFor(node);
        auto* surface = materialOf(protocol, layer);
        if (surface == nullptr || !layer->mapped() || !node->enabled) {
          continue;
        }
        // Promotion to overlay must not transfer an equal frame between bars.
        const float candidate = surface->current().material.frame;
        if (candidate > thickness || (owner != nullptr && candidate == thickness && surface->id() < owner->id())) {
          thickness = candidate;
          owner = surface;
        }
      }
    }
    return owner;
  }

  void collectEntries(const Protocol& protocol, LayerTrees trees, std::vector<Entry>& entries) {
    const auto* frame = frameOwner(protocol, trees);
    for (auto* tree : trees) {
      wlr_scene_node* node;
      wl_list_for_each(node, &tree->children, link) {
        auto* layer = layerFor(node);
        auto* surface = materialOf(protocol, layer);
        if (surface == nullptr) {
          continue;
        }
        const auto role = surface->current().role;
        int x, y;
        if (!layer->mapped()
            || !drawsMaterial(role)
            || (role == Role::Frame && surface != frame)
            || node->x == std::numeric_limits<int>::min()
            || node->y == std::numeric_limits<int>::min()
            || !wlr_scene_node_coords(node, &x, &y)) {
          surface->backing().hide();
          continue;
        }
        auto material = placed(*surface, *node);
        if (surface != frame) {
          material.frame = 0;
        }
        entries.push_back({.node = node, .layer = layer, .anchor = surface, .source = surface, .material = material});
      }
    }
  }

  bool unobstructed(
      const Protocol& protocol, const wlr_scene_node* lower, const wlr_scene_node* upper, const Region& area,
      std::span<wlr_scene_node* const> members
  ) {
    const auto* client = materialOf(protocol, layerFor(upper))->client();
    for (auto* link = lower->link.next; link != &upper->link; link = link->next) {
      wlr_scene_node* node;
      node = wl_container_of(link, node, link);
      if (!node->enabled || std::ranges::contains(members, node)) {
        continue;
      }
      const auto* layer = layerFor(node);
      if (layer == nullptr) {
        return false;
      }
      if (!layer->mapped()) {
        continue;
      }
      auto* blocker = materialOf(protocol, layer);
      if (blocker != nullptr && blocker->current().role == Role::Cleared && blocker->client() == client) {
        continue;
      }
      Region occupied(area.width(), area.height());
      wlr_box extents{};
      wlr_surface_get_extents(layer->layerSurface()->surface, &extents);
      const float x = static_cast<float>(node->x) + extents.x;
      const float y = static_cast<float>(node->y) + extents.y;
      occupied.add(x, y, x + extents.width, y + extents.height);
      if (blocker != nullptr && drawsMaterial(blocker->current().role)) {
        occupied.include(placed(*blocker, *node));
      }
      occupied.intersect(area);
      if (!occupied.empty()) {
        return false;
      }
    }
    return true;
  }

} // namespace umbriel::shellMaterial
