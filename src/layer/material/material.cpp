#include "layer/material/material.h"

#include "config/config.h"

#include <algorithm>
#include <cmath>

namespace umbriel::shellMaterial {

  bool sameBody(const Material& a, const Material& b) {
    return a.edge == b.edge
        && a.x == b.x
        && a.y == b.y
        && a.width == b.width
        && a.height == b.height
        && a.frame == b.frame
        && a.radius == b.radius
        && std::ranges::equal(a.corners, b.corners)
        && std::ranges::equal(a.tint, b.tint)
        && std::ranges::equal(a.border, b.border)
        && a.border_width == b.border_width
        && a.shadow_alpha == b.shadow_alpha
        && a.shadow_softness == b.shadow_softness
        && std::ranges::equal(a.shadow_color, b.shadow_color)
        && a.shadow_x == b.shadow_x
        && a.shadow_y == b.shadow_y
        && a.blur == b.blur
        && a.detached == b.detached
        && a.reveal == b.reveal;
  }

  void resolveShadow(Material& m) {
    const auto& cfg = config();
    const auto& style = cfg.appearance.shadow;
    const auto& rgba = cfg.colors.shadow;
    m.shadow_alpha = style.enabled ? m.shadow_alpha * rgba[3] : 0.0F;
    if (m.shadow_alpha > 0) {
      std::copy_n(rgba.begin(), 3, m.shadow_color);
      m.shadow_softness = static_cast<float>(style.softness);
      m.shadow_x = static_cast<float>(style.offsetX);
      m.shadow_y = static_cast<float>(style.offsetY);
    }
  }

  float padding(const Material& m, float offset) { return 1.0F + m.shadow_softness + std::abs(offset); }

} // namespace umbriel::shellMaterial
