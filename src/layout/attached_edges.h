#pragma once

#include <cstdint>
#include <span>
#include <vector>

struct wlr_box;

namespace umbriel {

  // For each box in `boxes`, return the `WLR_EDGE_*` bitmask of edges that touch another box's opposite edge with
  // positive overlap.
  std::vector<std::uint32_t> computeAttachedEdges(std::span<const wlr_box> boxes);

} // namespace umbriel
