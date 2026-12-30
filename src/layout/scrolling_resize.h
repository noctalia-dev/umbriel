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

} // namespace umbriel
