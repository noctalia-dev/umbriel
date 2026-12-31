#include "layer/material/shell_material.h"

#include "layer/material/group.h"
#include "layer/material/stack.h"
#include "layer/material/surface.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <vector>

namespace umbriel {
  using namespace shellMaterial;

  bool ShellMaterial::active(wlr_surface* surface) const {
    auto* material = m_protocol.find(surface);
    return material != nullptr && drawsMaterial(material->current().role);
  }

  bool ShellMaterial::alphaBlur(wlr_surface* surface) const {
    auto* material = m_protocol.find(surface);
    return material != nullptr && material->current().role == Role::AlphaBlur;
  }

  Dirty ShellMaterial::committed(wlr_surface* surface) {
    auto* material = m_protocol.find(surface);
    return material != nullptr ? material->applyCommit() : Dirty::None;
  }

  void ShellMaterial::updatePopup(wlr_surface* surface, wlr_scene_tree* tree, const wlr_box& geometry) {
    auto* popup = m_protocol.find(surface);
    if (popup == nullptr) {
      return;
    }
    auto material = popup->current().material;
    resolveShadow(material);
    if (tree == nullptr || !surface->mapped || popup->current().role != Role::Popup || material.shadow_alpha <= 0) {
      popup->backing().hide();
      return;
    }
    if (!popup->backing().showPopupShadow(tree, material, geometry)) {
      wl_client_post_no_memory(popup->client());
    }
  }

  void ShellMaterial::reserve(std::span<wlr_scene_tree* const> layers, const wlr_box& area, wlr_box& usable) const {
    auto* owner = frameOwner(m_protocol, layers);
    if (owner == nullptr) {
      return;
    }
    const int inset =
        std::min(static_cast<int>(std::ceil(owner->current().material.frame)), std::min(area.width, area.height) / 2);
    const int right = std::min(usable.x + usable.width, area.width - inset);
    const int bottom = std::min(usable.y + usable.height, area.height - inset);
    usable.x = std::max(usable.x, inset);
    usable.y = std::max(usable.y, inset);
    usable.width = std::max(0, right - usable.x);
    usable.height = std::max(0, bottom - usable.y);
  }

  void ShellMaterial::update(wlr_scene_output* output, std::span<wlr_scene_tree* const> layers) {
    int width, height;
    wlr_output_transformed_resolution(output->output, &width, &height);
    if (width <= 0 || height <= 0) {
      return;
    }
    const Canvas canvas{
        .output = output,
        .width = static_cast<int>(std::ceil(static_cast<double>(width) / output->output->scale)),
        .height = static_cast<int>(std::ceil(static_cast<double>(height) / output->output->scale)),
    };
    std::vector<Entry> entries;
    try {
      collectEntries(m_protocol, layers, entries);
      drawEntries(m_protocol, canvas, entries);
    } catch (const std::bad_alloc&) {
      for (auto& entry : entries) {
        entry.anchor->backing().hide();
      }
      if (!entries.empty()) {
        wl_client_post_no_memory(entries.front().anchor->client());
      }
    }
  }

} // namespace umbriel
