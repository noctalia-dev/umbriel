#pragma once

#include "layout/layout.h"

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  // The boxes of the master area and the stacks beside it.
  struct MasterBoxes {
    wlr_box master{};
    wlr_box stack{};
    wlr_box secondStack{};
  };

  // How the master layout divides its content area between its areas.
  struct MasterGeometry {
    wlr_box content{};
    int gap = 0;
    double fraction = 0.55;
    MasterPosition position = MasterPosition::Left;

    // The boxes while the master area has every stack its position allows beside it. Center mode keeps the master box
    // centered: both sides share what the master fraction leaves, so an odd remainder goes to the second side.
    MasterBoxes split() const;
    // The boxes in center mode while the master area is empty and both stacks share the content area.
    MasterBoxes stacksOnly() const;
  };

} // namespace umbriel
