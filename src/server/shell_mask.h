#pragma once

#include "server/shell_outline.h"

#include <pixman.h>
#include <vector>

struct fx_shell_material;
struct fx_shell_tile;
struct wlr_output;

namespace umbriel::shellMaterial {
  class ShellMask {
  public:
    ShellMask();
    ~ShellMask();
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
