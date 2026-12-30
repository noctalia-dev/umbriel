#pragma once

#include "layout/layout.h"

namespace umbriel {

  class View;

  // What a layout must know of the client behind an opaque View to size it: its size limits, title bar and state.
  // Layouts are given this lookup, which keeps layout/ free of view/ and its geometry testable.
  LayoutConstraints viewLayoutConstraints(const View* view);

} // namespace umbriel
