#include "workspace/view_constraints.h"

#include "scene/desktop_output.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "workspace/workspace.h"

#include <algorithm>

namespace umbriel {

  LayoutConstraints viewLayoutConstraints(const View* view) {
    const SizeHints hints = view != nullptr ? view->role().sizeHints() : SizeHints{};
    const int titleBar = view != nullptr ? view->chrome().titleBarHeight() : 0;
    const bool fullscreen = view != nullptr && view->role().scheduledFullscreen();
    LayoutStruts fullscreenInsets;
    if (fullscreen) {
      const Workspace* workspace = view->workspace();
      const DesktopOutput* output = workspace != nullptr ? workspace->output() : nullptr;
      if (output != nullptr) {
        const wlr_box full = output->layoutBox();
        const wlr_box usable = output->usableArea();
        if (!wlr_box_empty(&usable)) {
          fullscreenInsets = {
              .left = std::max(0, usable.x - full.x),
              .right = std::max(0, full.x + full.width - usable.x - usable.width),
              .top = std::max(0, usable.y - full.y),
              .bottom = std::max(0, full.y + full.height - usable.y - usable.height),
          };
        }
      }
    }
    return {
        .minWidth = hints.minWidth,
        .minHeight = hints.minHeight + titleBar,
        .maxWidth = hints.maxWidth,
        .maxHeight = hints.maxHeight > 0 ? hints.maxHeight + titleBar : 0,
        .fullscreen = fullscreen,
        .maximizedToEdges = view != nullptr && view->maximize().toEdges(),
        .fullscreenInsets = fullscreenInsets,
    };
  }

} // namespace umbriel
