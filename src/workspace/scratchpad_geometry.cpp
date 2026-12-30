#include "workspace/scratchpad_geometry.h"

#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace umbriel {

  void
  remapScratchpadWindow(View& view, const wlr_box& from, const wlr_box& to, bool proportionalSize, bool reposition) {
    if (view.placement().tiled() || from.width <= 0 || from.height <= 0 || to.width <= 0 || to.height <= 0) {
      return;
    }
    const SizeHints hints = view.role().sizeHints();
    const auto proportionalExtent = [](int size, int previous, int target) {
      const long scaled = std::lround(static_cast<double>(size) * target / previous);
      return static_cast<int>(std::clamp(scaled, 1L, static_cast<long>(std::numeric_limits<int>::max())));
    };
    const auto resize = [&](wlr_box& box) {
      if (proportionalSize) {
        box.width = clampWidth(proportionalExtent(box.width, from.width, to.width), hints);
        box.height = clampHeight(proportionalExtent(box.height, from.height, to.height), hints);
      }
    };
    const auto remap = [&](wlr_box& box) {
      const double xFraction = static_cast<double>(box.x - from.x) / from.width;
      const double yFraction = static_cast<double>(box.y - from.y) / from.height;
      const int newX = to.x + static_cast<int>(std::lround(xFraction * to.width));
      const int newY = to.y + static_cast<int>(std::lround(yFraction * to.height));
      resize(box);
      box.x = std::clamp(newX, to.x, to.x + std::max(0, to.width - box.width));
      box.y = std::clamp(newY, to.y, to.y + std::max(0, to.height - box.height));
    };
    view.floatingGeometry().mapRestoreBoxes(remap);

    const bool managedSize = view.role().scheduledFullscreen()
        || view.role().currentFullscreen()
        || view.maximize().toEdges()
        || view.maximize().floatingMaximized();
    const auto [width, height] = proportionalSize && !managedSize
        ? view.floatingSize().current()
        : std::array{view.role().currentSize().width, view.role().currentSize().height};
    wlr_box box{view.motion().layoutX(), view.motion().layoutY(), width, height};
    if (reposition) {
      remap(box);
    } else {
      resize(box);
    }
    if (reposition) {
      view.motion().cancel();
      view.motion().setPosition(box.x, box.y);
    }
    if (proportionalSize && !managedSize && (box.width != width || box.height != height)) {
      view.floatingSize().request(box.width, box.height);
      view.presentation().beginResizeAnimation(box.width, box.height);
    }
  }

} // namespace umbriel
