#pragma once

#include <optional>

namespace umbriel {

  class View;
  class Workspace;

  // Where the overview closes to when the user picked something in it.
  struct OverviewLanding {
    // Null keeps the active workspace.
    Workspace* workspace = nullptr;
    // Null lets normal refocus choose.
    View* focus = nullptr;
    // The pointer follows the window, when the cursor is set to follow focus.
    bool warpCursor = false;
  };

  // What a key did in the open overview.
  struct OverviewKeyResult {
    bool handled = false;
    // Set when the key closes the overview.
    std::optional<OverviewLanding> landing = std::nullopt;
  };

} // namespace umbriel
