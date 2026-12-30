#include "workspace/scratchpad_returns.h"

#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  ScratchpadReturns::Place& ScratchpadReturns::placeOf(const View* view) {
    if (const auto place = std::ranges::find(m_places, view, &Place::view); place != m_places.end()) {
      return *place;
    }
    Place& place = m_places.emplace_back();
    place.view = view;
    return place;
  }

  void ScratchpadReturns::remember(const View* view, DesktopOutput* output, Workspace* workspace) {
    const bool tiled = placeOf(view).tiled;
    Place& place = placeOf(view);
    place = {};
    place.view = view;
    place.tiled = tiled;
    if (workspace != nullptr) {
      place.workspace = workspace->name();
      place.workspaceIndex = workspace->index();
      place.workspaceNamed = workspace->named();
      if (workspace->home().origin()) {
        place.anchor = workspace->reserveForLaunch();
        place.displaced = workspace->home().origin();
      }
      if (workspace->output() != nullptr) {
        output = workspace->output();
      }
    }
    if (output != nullptr && output->wlr()->name != nullptr) {
      place.output = output->wlr()->name;
    }
  }

  void ScratchpadReturns::setTiled(const View* view, bool tiled) { placeOf(view).tiled = tiled; }

  DesktopOutput* ScratchpadReturns::outputOf(const View* view) const {
    const auto place = std::ranges::find(m_places, view, &Place::view);
    return place != m_places.end() ? m_outputs.named(place->output) : nullptr;
  }

  void ScratchpadReturns::forget(const View* view) {
    std::erase_if(m_places, [view](const Place& place) { return place.view == view; });
  }

  Workspace* ScratchpadReturns::atHome(WorkspaceGroup& home, const DisplacedWorkspace& origin) {
    Workspace* workspace = nullptr;
    if (origin.workspaceNamed) {
      workspace = home.workspaceNamed(origin.workspaceName);
    } else {
      if (home.dynamic()) {
        while (home.workspaceCount() <= origin.workspaceIndex) {
          if (home.insertDynamicWorkspace(home.workspaceCount()) == nullptr) {
            break;
          }
        }
      }
      workspace = home.workspaceAt(origin.workspaceIndex);
      if (home.dynamic() && workspace != nullptr && (workspace->named() || workspace->home().origin())) {
        workspace = home.insertDynamicWorkspace(origin.workspaceIndex);
      }
    }
    return workspace != nullptr && !workspace->home().origin() ? workspace : home.nativeWorkspace();
  }

  Workspace* ScratchpadReturns::refuge(const Place& place, DesktopOutput* preferred) const {
    if (const auto anchor = place.anchor.lock(); anchor != nullptr && anchor->workspace != nullptr) {
      Workspace* saved = anchor->workspace;
      if (saved->home().origin() && saved->onPoweredOutput() && saved->output()->desktopEnabled()) {
        return saved;
      }
    }
    return m_displacement.refugeFor(place.displaced, preferred);
  }

  Workspace* ScratchpadReturns::savedOn(WorkspaceGroup& group, DesktopOutput& output, const Place& place) {
    if (place.workspace.empty()) {
      return nullptr;
    }
    if (!place.workspaceNamed) {
      Workspace* workspace = group.workspaceAtClamped(place.workspaceIndex);
      return group.dynamic() && workspace != nullptr && workspace->named()
          ? group.insertDynamicWorkspace(place.workspaceIndex)
          : workspace;
    }
    Workspace* found = m_inventory.findByName(place.workspace);
    if (found == nullptr || found->attached()) {
      return found != nullptr && found->onPoweredOutput() ? found : nullptr;
    }
    const auto plan = m_inventory.planCreation(place.workspace, false, &output);
    const auto materialized = plan ? m_inventory.materialize(*plan) : std::unexpected(plan.error());
    return materialized && *materialized != nullptr && (*materialized)->attached() ? *materialized : nullptr;
  }

  ScratchpadReturns::Destination ScratchpadReturns::take(const View* view, Workspace* target, DesktopOutput* fallback) {
    const Place place = placeOf(view);
    forget(view);
    Destination to{.workspace = target, .output = nullptr, .tiled = place.tiled, .displacedFrom = nullptr};
    if (target != nullptr) {
      to.output = target->output();
    }
    if (to.output == nullptr) {
      to.output = m_outputs.named(place.output);
    }
    if (to.output == nullptr) {
      to.output = fallback;
    }
    if (target != nullptr) {
      return to;
    }
    if (place.displaced) {
      DesktopOutput* homeOutput = m_outputs.named(place.displaced->outputName);
      if (WorkspaceGroup* home = homeOutput != nullptr ? m_inventory.groupOn(homeOutput) : nullptr) {
        to.output = homeOutput;
        to.workspace = atHome(*home, *place.displaced);
      } else {
        to.workspace = refuge(place, to.output);
        to.displacedFrom = place.displaced;
      }
    } else if (WorkspaceGroup* group = m_inventory.groupOn(to.output)) {
      to.workspace = savedOn(*group, *to.output, place);
    }
    if (to.workspace != nullptr && to.workspace->attached()) {
      to.output = to.workspace->output();
    } else if (
        const WorkspaceGroup* group = m_inventory.groupOn(to.output); to.workspace == nullptr && group != nullptr
    ) {
      to.workspace = group->active();
    }
    return to;
  }

} // namespace umbriel
