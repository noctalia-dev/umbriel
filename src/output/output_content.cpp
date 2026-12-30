#include "output/output_content.h"

#include "core/seat_focus.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "view/registry.h"
#include "view/view.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>

namespace umbriel {

  WorkspaceGroup* OutputContent::workspaces(const DesktopOutput& output) const {
    return m_desktop.workspaces.groupOn(&output);
  }

  View* OutputContent::focused(const DesktopOutput& output) const {
    wlr_surface* surface = m_seat.surface();
    View* view = surface != nullptr ? View::fromSurface(surface) : nullptr;
    return view != nullptr && view->mapped() && view->currentOutput() == &output ? view : nullptr;
  }

  bool OutputContent::holdsFullscreen(const DesktopOutput& output, const View* ignored) const {
    const WorkspaceGroup* group = workspaces(output);
    return group != nullptr && group->active() != nullptr && group->active()->holdsFullscreenView(ignored);
  }

  bool OutputContent::holdsFullscreenAnywhere(const DesktopOutput& output) const {
    const WorkspaceGroup* group = workspaces(output);
    if (group == nullptr) {
      return false;
    }
    for (size_t index = 0; index < group->workspaceCount(); ++index) {
      if (group->workspaceAt(index)->holdsFullscreenView()) {
        return true;
      }
    }
    return false;
  }

  bool OutputContent::shownFullscreen(const View& view, const DesktopOutput& output) {
    return view.mapped()
        && view.onActiveWorkspace()
        && view.currentOutput() == &output
        && (view.role().scheduledFullscreen() || view.role().currentFullscreen());
  }

  View* OutputContent::fullscreenPresenter(const DesktopOutput& output) const {
    const WorkspaceGroup* group = workspaces(output);
    const Workspace* workspace = group != nullptr ? group->active() : nullptr;
    if (workspace == nullptr) {
      return nullptr;
    }
    const auto presents = [&output](const View* view) {
      return view != nullptr
          && shownFullscreen(*view, output)
          && view->role().scheduledFullscreen()
          && view->role().currentFullscreen();
    };
    if (View* focused = workspace->focusedView(); presents(focused)) {
      return focused;
    }
    const auto& views = workspace->allViews();
    const auto candidate = std::ranges::find_if(views, presents);
    return candidate != views.end() ? *candidate : nullptr;
  }

  View* OutputContent::find(const std::function<bool(const View&)>& accepts) const {
    const auto views = m_desktop.views.all();
    const auto found =
        std::ranges::find_if(views, [&accepts](const auto& view) { return view != nullptr && accepts(*view); });
    return found != views.end() ? found->get() : nullptr;
  }

  bool OutputContent::overviewActive() const { return m_desktop.overview.active(); }

  bool OutputContent::backgroundCovered(const DesktopOutput& output) const {
    return std::ranges::any_of(m_desktop.layers.all(), [&output, box = output.layoutBox()](const auto& layer) {
      return layer->output() == &output && layer->coversBackground(box);
    });
  }

} // namespace umbriel
