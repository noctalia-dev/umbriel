// Adapted from trivisa-itihasa/umbriel-glass, patch 0003 by trivisa-itihasa (MIT, see LICENSE).
// https://github.com/trivisa-itihasa/umbriel-glass/tree/7d3983f82752e84a9e8e2fc8819dd49712f90acd
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <pixman.h>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct fx_animation_parameters;

namespace umbriel {
  inline constexpr uint32_t kEdgeTop = 1;
  inline constexpr uint32_t kEdgeBottom = 2;
  inline constexpr uint32_t kEdgeLeft = 4;
  inline constexpr uint32_t kEdgeRight = 8;
  inline constexpr size_t kMaxGlassBodies = 8;
  struct GlassBody {
    wlr_box area{}; // Bounding rectangle including outward flares.
    wlr_box box{};
    std::array<float, 4> radii{}; // TL, TR, BL, BR. Negative radii flare outward.
    uint32_t open = 0;
    uint32_t flareEdge = 0;
    bool flat = false;
  };

  // Recovers the outlines behind a client's blur region, which arrives as a stack of one-pixel steps: one body per
  // connected part, with its corner radii, outward flares, and the edges where it joins the output's edge (`output`,
  // in the region's coordinates; may be empty) or another surface.
  std::vector<GlassBody> glassBodies(const pixman_region32_t& region, const wlr_box& output);

  // A null region selects the whole surface. A region without recoverable bodies draws flat.
  void fillShapeUniforms(fx_animation_parameters& parameters, const std::vector<GlassBody>* bodies);

} // namespace umbriel
