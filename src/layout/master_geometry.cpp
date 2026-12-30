#include "layout/master_geometry.h"

#include <algorithm>
#include <cmath>

namespace umbriel {

  MasterBoxes MasterGeometry::split() const {
    const auto columnAt = [this](int x, int width) {
      return wlr_box{.x = x, .y = content.y, .width = width, .height = content.height};
    };
    MasterBoxes boxes;
    if (position == MasterPosition::Center) {
      const int available = std::max(3, content.width - 2 * gap);
      const int master = std::clamp(static_cast<int>(std::lround(fraction * available)), 1, available - 2);
      const int side = (available - master) / 2;
      boxes.stack = columnAt(content.x, side);
      boxes.master = columnAt(content.x + side + gap, master);
      boxes.secondStack = columnAt(boxes.master.x + master + gap, available - master - side);
      return boxes;
    }
    const int available = std::max(2, content.width - gap);
    const int master = std::clamp(static_cast<int>(std::lround(fraction * available)), 1, available - 1);
    const int stack = available - master;
    const bool masterLeft = position == MasterPosition::Left;
    boxes.master = columnAt(masterLeft ? content.x : content.x + stack + gap, master);
    boxes.stack = columnAt(masterLeft ? content.x + master + gap : content.x, stack);
    return boxes;
  }

  MasterBoxes MasterGeometry::stacksOnly() const {
    MasterBoxes boxes{.master = {}, .stack = content, .secondStack = content};
    boxes.stack.width = (content.width - gap) / 2;
    boxes.secondStack.x = content.x + boxes.stack.width + gap;
    boxes.secondStack.width = content.width - gap - boxes.stack.width;
    return boxes;
  }

} // namespace umbriel
