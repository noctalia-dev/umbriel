#pragma once

#include "layer/material/material.h"

#include <pixman.h>

namespace umbriel::shellMaterial {

  // Output-local logical pixels that materials reach, clipped to the output. Operations throw std::bad_alloc.
  class Region {
  public:
    Region(int width, int height) : m_width(width), m_height(height) { pixman_region32_init(&m_pixels); }
    ~Region() { pixman_region32_fini(&m_pixels); }

    Region(const Region&) = delete;
    Region& operator=(const Region&) = delete;

    int width() const { return m_width; }
    int height() const { return m_height; }
    bool empty() const { return !pixman_region32_not_empty(&m_pixels); }
    const pixman_region32_t& pixels() const { return m_pixels; }
    pixman_region32_t& pixels() { return m_pixels; }

    void add(float left, float top, float right, float bottom);
    // The whole material with its flares, frame and shadow.
    void include(const Material& m);
    // Only the panel joined to the material.
    void includePanel(const Material& m);

    void assign(const Region& other);
    void unite(const Region& other);
    void intersect(const Region& other);
    void subtract(const Region& other);
    // Drops everything outside the output's perimeter of this thickness.
    void intersectInterior(int thickness);

    void damage(wlr_scene_output* output) const;

  private:
    pixman_region32_t m_pixels;
    int m_width, m_height;
  };

} // namespace umbriel::shellMaterial
