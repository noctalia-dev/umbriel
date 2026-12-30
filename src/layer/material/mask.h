#pragma once

#include "layer/material/outline.h"

#include <pixman.h>
#include <vector>

struct fx_shell_material;
struct fx_shell_tile;
struct wlr_output;

namespace umbriel::shellMaterial {
  // The coverage, stroke and shadow of an outline, rasterized into output-aligned tiles. Unchanged tiles are kept.
  class OutlineMask {
  public:
    OutlineMask();
    ~OutlineMask();
    bool update(
        wlr_output* output, const Outline& outline, const pixman_region32_t& clip, fx_shell_material& material,
        pixman_region32_t& damage
    );

  private:
    struct Tile;
    std::vector<Tile> m_tiles;
    std::vector<fx_shell_tile> m_view;
  };
} // namespace umbriel::shellMaterial
