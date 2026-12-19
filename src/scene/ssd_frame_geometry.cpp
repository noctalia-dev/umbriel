#include "scene/ssd_frame_geometry.h"

#include <algorithm>
#include <cmath>
#include <ranges>

extern "C" {
#include <wlr/util/edges.h>
}

namespace umbriel {
  namespace {
    int cornerInsetAt(int radius, int y) {
      if (radius <= y) {
        return 0;
      }
      return static_cast<int>(std::ceil(radius - std::sqrt(static_cast<double>(y) * (2 * radius - y)))) + 1;
    }
  } // namespace

  int titleBarButtonDiameter(int height, int size) {
    if (size >= 0) {
      return std::clamp(size, 1, std::max(1, height));
    }
    const int diameter = std::max(8, (height + 1) / 2);
    if ((height - diameter) % 2 == 0) {
      return diameter;
    }
    return diameter > 8 ? diameter - 1 : diameter + 1;
  }

  TitleBarLayout titleBarLayout(
      int width, int height, TitleBarButtonSide side, std::span<const TitleBarButton> shown,
      const TitleBarButtonGeometry& geometry, int radius, int titleHeight
  ) {
    const int diameter = titleBarButtonDiameter(height, geometry.size);
    const int verticalInset = (height - diameter) / 2;
    // Keep the complete button box inside the top arc, including its antialiased edge.
    const int cornerInset = cornerInsetAt(radius, verticalInset);
    int padding = geometry.padding < 0 ? verticalInset : geometry.padding;
    padding = std::max(padding, cornerInset);
    int gap = geometry.gap;
    const int count = static_cast<int>(shown.size());
    // Shrink the padding, then the gap, to fit a narrow bar. Buttons keep their size; the innermost ones that still do
    // not fit get no slot, so they are neither drawn nor clickable.
    if (count > 0) {
      padding = std::max(cornerInset, std::min(padding, width - cornerInset - count * diameter - (count - 1) * gap));
      if (count > 1) {
        gap = std::max(0, std::min(gap, (width - cornerInset - count * diameter - padding) / (count - 1)));
      }
    }
    const int titlePadding =
        std::max(kTitleBarTitlePadding, cornerInsetAt(radius, std::max(0, (height - titleHeight) / 2)));
    TitleBarLayout result{.title = {titlePadding, 0, 0, height}, .appIcon = std::nullopt, .gap = gap};
    // Walk from the edge inward: the last listed button is outermost.
    int x = side == TitleBarButtonSide::Right ? width - padding - diameter : padding;
    const int step = side == TitleBarButtonSide::Right ? -(diameter + gap) : diameter + gap;
    std::optional<int> innermost;
    for (const TitleBarButton button : std::views::reverse(shown)) {
      auto& slot = result.buttons[static_cast<size_t>(button)];
      if (slot) {
        continue;
      }
      if (x < cornerInset || x + diameter > width - cornerInset) {
        break;
      }
      slot = wlr_box{x, verticalInset, diameter, diameter};
      innermost = x;
      x += step;
    }
    if (side == TitleBarButtonSide::Right) {
      const int right = std::min(width - titlePadding, innermost.value_or(width) - kTitleBarTitlePadding);
      result.title.width = std::max(0, right - result.title.x);
    } else {
      if (innermost) {
        result.title.x = std::max(titlePadding, *innermost + diameter + kTitleBarTitlePadding);
      }
      result.title.width = std::max(0, width - result.title.x - titlePadding);
    }
    return result;
  }

  void layoutAppIcon(TitleBarLayout& layout, int width, TitleAlign iconAlign, TitleAlign titleAlign, int labelWidth) {
    constexpr int gap = 6;
    auto& title = layout.title;
    const int size = std::min(title.height, titleBarButtonDiameter(title.height, -1));
    if (size <= 0 || title.width < size) {
      return;
    }
    // A button owns half the adjacent gap, which can extend past the normal title padding.
    int left = title.x;
    int right = title.x + title.width;
    for (const auto& button : layout.buttons) {
      if (!button) {
        continue;
      }
      if (button->x < title.x) {
        left = std::max(left, button->x + button->width + (layout.gap + 1) / 2);
      } else {
        right = std::min(right, button->x - layout.gap / 2);
      }
    }
    if (right - left < size) {
      return;
    }
    title.x = left;
    title.width = right - left;
    int x = titleBarLabelX(layout, width, size, iconAlign);
    if (iconAlign == TitleAlign::Center && titleAlign == TitleAlign::Center) {
      // Measure the label first, then center the combined group within the same button constraints.
      const int group = size + (labelWidth > 0 ? gap + labelWidth : 0);
      x = titleBarLabelX(layout, width, group, TitleAlign::Center);
      if (labelWidth >= 0) {
        title.x = std::min(right, x + size + gap);
        title.width = labelWidth;
      } else {
        title.width = std::max(0, title.width - size - gap);
      }
    } else if (iconAlign == TitleAlign::Right || (iconAlign == TitleAlign::Center && titleAlign == TitleAlign::Left)) {
      title.width = std::max(0, x - gap - title.x);
    } else {
      title.x = std::min(right, x + size + gap);
      title.width = right - title.x;
    }
    layout.appIcon = wlr_box{x, (title.height - size) / 2, size, size};
  }

  int titleBarLabelX(const TitleBarLayout& layout, int width, int labelWidth, TitleAlign align) {
    const wlr_box& title = layout.title;
    const int last = title.x + std::max(0, title.width - labelWidth);
    switch (align) {
    case TitleAlign::Left:
      return title.x;
    case TitleAlign::Center:
      return std::clamp((width - labelWidth) / 2, title.x, last);
    case TitleAlign::Right:
      return last;
    }
    return title.x;
  }

  SsdFramePoint ssdFramePointAt(
      int cw, int ch, int h, int b, bool resizable, TitleBarButtonSide side, std::span<const TitleBarButton> shown,
      const TitleBarButtonGeometry& geometry, double x, double y, int radius
  ) {
    if (cw <= 0 || ch <= 0 || h < 0) {
      return {};
    }
    if (x >= 0 && x < cw && y >= -h && y < 0) {
      const TitleBarLayout layout = titleBarLayout(cw, h, side, shown, geometry, radius);
      const auto inButton = [&layout, x, cw](TitleBarButton button) {
        const std::optional<wlr_box>& box = layout.button(button);
        if (!box) {
          return false;
        }
        const int left = std::max(0, box->x - layout.gap / 2);
        const int right = std::min(cw, box->x + box->width + (layout.gap + 1) / 2);
        return x >= left && x < right;
      };
      if (inButton(TitleBarButton::Close)) {
        return {SsdFramePart::Close, 0};
      }
      if (inButton(TitleBarButton::Maximize)) {
        return {SsdFramePart::Maximize, 0};
      }
      if (inButton(TitleBarButton::Minimize)) {
        return {SsdFramePart::Minimize, 0};
      }
      return {SsdFramePart::TitleBar, 0};
    }
    if (!resizable
        || x < -b - kSsdResizeBand
        || x >= cw + b + kSsdResizeBand
        || y < -h - b - kSsdResizeBand
        || y >= ch + b + kSsdResizeBand) {
      return {};
    }
    uint32_t edges = 0;
    if (x < 0) {
      edges |= WLR_EDGE_LEFT;
    }
    if (x >= cw) {
      edges |= WLR_EDGE_RIGHT;
    }
    if (y < -h) {
      edges |= WLR_EDGE_TOP;
    }
    if (y >= ch) {
      edges |= WLR_EDGE_BOTTOM;
    }
    if (edges == 0) {
      return {};
    }
    if ((edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0) {
      if (y < -h - b + kSsdResizeCorner) {
        edges |= WLR_EDGE_TOP;
      }
      if (y >= ch + b - kSsdResizeCorner) {
        edges |= WLR_EDGE_BOTTOM;
      }
    }
    if ((edges & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM)) != 0) {
      if (x < -b + kSsdResizeCorner) {
        edges |= WLR_EDGE_LEFT;
      }
      if (x >= cw + b - kSsdResizeCorner) {
        edges |= WLR_EDGE_RIGHT;
      }
    }
    return {SsdFramePart::Resize, edges};
  }

  wlr_box contentBoxInTile(const wlr_box& tile, int titleBarHeight) {
    return {tile.x, tile.y + titleBarHeight, tile.width, std::max(1, tile.height - titleBarHeight)};
  }
} // namespace umbriel
