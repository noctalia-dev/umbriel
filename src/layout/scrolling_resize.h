#pragma once

#include <cstdint>
#include <memory>

struct wlr_box;

namespace umbriel {

  class ScrollingLayout;
  class View;
  struct ResizeGrab;

  // Resize session over the column and the row boundary behind `edges`, which ends the column's own maximize. Null when
  // the view is in no column.
  std::unique_ptr<ResizeGrab>
  beginScrollingResize(ScrollingLayout& layout, const View* view, uint32_t edges, const wlr_box& usable);

  // Resize session over the divider between the view's column, or its unit of the column's stack, and a neighbour:
  // the one behind `preferred`, else the one behind `opposite`. Null without a neighbour on that axis, or when either
  // column is full width.
  std::unique_ptr<ResizeGrab> beginScrollingSplitResize(
      ScrollingLayout& layout, const View* view, uint32_t preferred, uint32_t opposite, const wlr_box& usable
  );

} // namespace umbriel
