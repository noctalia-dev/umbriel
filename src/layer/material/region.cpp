#include "layer/material/region.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace umbriel::shellMaterial {
  namespace {
    void require(bool allocated) {
      if (!allocated) {
        throw std::bad_alloc{};
      }
    }
  } // namespace

  void Region::add(float left, float top, float right, float bottom) {
    left = std::max(0.0F, left);
    top = std::max(0.0F, top);
    right = std::min(static_cast<float>(m_width), right);
    bottom = std::min(static_cast<float>(m_height), bottom);
    if (left >= right || top >= bottom) {
      return;
    }
    const int x = static_cast<int>(std::floor(left));
    const int y = static_cast<int>(std::floor(top));
    const int w = static_cast<int>(std::ceil(right)) - x;
    const int h = static_cast<int>(std::ceil(bottom)) - y;
    require(pixman_region32_union_rect(&m_pixels, &m_pixels, x, y, w, h));
  }

  void Region::include(const Material& m) {
    const float dx = padding(m, m.shadow_x);
    const float dy = padding(m, m.shadow_y);
    const float limit = 0.5F * std::min(m.width, m.height);
    const float flare = m.detached ? 0.0F : std::clamp(-*std::ranges::min_element(m.corners), 0.0F, limit);
    float l = m.x - dx - flare, t = m.y - dy - flare;
    float r = m.x + m.width + dx + flare, b = m.y + m.height + dy + flare;
    if (m.detached) {
      switch (m.edge) {
      case 0:
        b = std::min(b, m.y + m.reveal + 1);
        break;
      case 1:
        t = std::max(t, m.y + m.height - m.reveal - 1);
        break;
      case 2:
        r = std::min(r, m.x + m.reveal + 1);
        break;
      case 3:
        l = std::max(l, m.x + m.width - m.reveal - 1);
        break;
      }
    }
    add(l, t, r, b);
    if (m.frame > 0) {
      const auto w = static_cast<float>(m_width), h = static_cast<float>(m_height);
      add(0, 0, w, m.frame + dy);
      add(0, h - m.frame - dy, w, h);
      add(0, 0, m.frame + dx, h);
      add(w - m.frame - dx, 0, w, h);
      const float radius = std::min(limit, std::max(flare, *std::ranges::max_element(m.corners)));
      if (radius > 0) {
        // Rounded corners of the inner hole, including the two displaced by a flush bar.
        const float rw = m.frame + dx + radius, rh = m.frame + dy + radius;
        const float left = m.edge == 2 ? std::max(rw, m.x + m.width + dx + radius) : rw;
        const float right = m.edge == 3 ? std::min(w - rw, m.x - dx - radius) : w - rw;
        const float top = m.edge == 0 ? std::max(rh, m.y + m.height + dy + radius) : rh;
        const float bottom = m.edge == 1 ? std::min(h - rh, m.y - dy - radius) : h - rh;
        add(0, 0, left, top);
        add(right, 0, w, top);
        add(0, bottom, left, h);
        add(right, bottom, w, h);
      }
    }
    includePanel(m);
  }

  void Region::includePanel(const Material& m) {
    if (m.depth <= 0) {
      return;
    }
    const float dx = padding(m, m.shadow_x);
    const float dy = padding(m, m.shadow_y);
    const float x = m.edge == 3 ? m.x - m.depth : m.x + m.width;
    const float y = m.edge == 1 ? m.y - m.depth : m.y + m.height;
    const float a = m.panel_start - m.panel_radius, b = m.panel_end + m.panel_radius;
    const float pad = std::min(m.border_width + m.panel_radius, m.edge < 2 ? m.height : m.width);
    if (m.edge < 2) {
      add(a - dx, y - dy - pad, b + dx, y + m.depth + dy + pad);
    } else {
      add(x - dx - pad, a - dy, x + m.depth + dx + pad, b + dy);
    }
  }

  void Region::assign(const Region& other) { require(pixman_region32_copy(&m_pixels, &other.m_pixels)); }

  void Region::unite(const Region& other) { require(pixman_region32_union(&m_pixels, &m_pixels, &other.m_pixels)); }

  void Region::intersect(const Region& other) {
    require(pixman_region32_intersect(&m_pixels, &m_pixels, &other.m_pixels));
  }

  void Region::subtract(const Region& other) {
    require(pixman_region32_subtract(&m_pixels, &m_pixels, &other.m_pixels));
  }

  void Region::intersectInterior(int thickness) {
    require(pixman_region32_intersect_rect(
        &m_pixels, &m_pixels, thickness, thickness, m_width - 2 * thickness, m_height - 2 * thickness
    ));
  }

  void Region::damage(wlr_scene_output* output) const {
    const float scale = output->output->scale;
    int count;
    const auto* boxes = pixman_region32_rectangles(&m_pixels, &count);
    for (int i = 0; i < count; ++i) {
      const auto& box = boxes[i];
      const int x = static_cast<int>(std::floor(box.x1 * scale));
      const int y = static_cast<int>(std::floor(box.y1 * scale));
      const wlr_box damage{
          x, y, static_cast<int>(std::ceil(box.x2 * scale)) - x, static_cast<int>(std::ceil(box.y2 * scale)) - y
      };
      wlr_scene_output_damage_box(output, &damage);
    }
  }

} // namespace umbriel::shellMaterial
