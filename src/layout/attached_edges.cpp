#include "layout/attached_edges.h"

#include <algorithm>
// clang-format off
#include "wlr.h"
// clang-format on

namespace umbriel {

  std::vector<std::uint32_t> computeAttachedEdges(std::span<const wlr_box> boxes) {
    std::vector<std::uint32_t> edges(boxes.size(), WLR_EDGE_NONE);
    for (std::size_t i = 0; i < boxes.size(); ++i) {
      const wlr_box& a = boxes[i];
      if (a.width <= 0 || a.height <= 0) {
        continue;
      }
      const int aRight = a.x + a.width;
      const int aBottom = a.y + a.height;
      for (std::size_t j = i + 1; j < boxes.size(); ++j) {
        const wlr_box& b = boxes[j];
        if (b.width <= 0 || b.height <= 0) {
          continue;
        }
        const int bRight = b.x + b.width;
        const int bBottom = b.y + b.height;

        if (std::max(a.y, b.y) < std::min(aBottom, bBottom)) {
          if (aRight == b.x) {
            edges[i] |= WLR_EDGE_RIGHT;
            edges[j] |= WLR_EDGE_LEFT;
          } else if (bRight == a.x) {
            edges[i] |= WLR_EDGE_LEFT;
            edges[j] |= WLR_EDGE_RIGHT;
          }
        }

        if (std::max(a.x, b.x) < std::min(aRight, bRight)) {
          if (aBottom == b.y) {
            edges[i] |= WLR_EDGE_BOTTOM;
            edges[j] |= WLR_EDGE_TOP;
          } else if (bBottom == a.y) {
            edges[i] |= WLR_EDGE_TOP;
            edges[j] |= WLR_EDGE_BOTTOM;
          }
        }
      }
    }
    return edges;
  }

} // namespace umbriel
