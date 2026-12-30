#include "workspace/workspace_displacement.h"

#include "config/config.h"
#include "config/store.h"
#include "core/log.h"
#include "layout/scrolling.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("workspace");

    bool sameHome(const auto& left, const auto& right) {
      return left.outputName == right.outputName
          && left.workspaceName == right.workspaceName
          && left.workspaceIndex == right.workspaceIndex
          && left.workspaceNamed == right.workspaceNamed;
    }

    LayoutCapture captureLayout(const Workspace& workspace) {
      return workspace.scrollingLayout() != nullptr
          ? workspace.scrollingLayout()->captureStateForViewport(workspace.scrollViewportExtent())
          : workspace.layout().captureState();
    }

    // Applies the extent a rule gave the window's named column while it was away.
    void replayColumnExtent(Workspace& workspace, View& view, const DisplacedHome& home) {
      if (view.openingRules().columnName()
          && (home.pendingNamedScrollingColumnExtentPx || home.pendingNamedScrollingColumnExtent)) {
        workspace.applyTileExtent(
            view, home.pendingNamedScrollingColumnExtentPx, home.pendingNamedScrollingColumnExtent, false
        );
      }
    }
  } // namespace

  WorkspaceDisplacement::WorkspaceDisplacement(
      wl_event_loop* loop, const DesktopOutputs& outputs, ViewRegistry& views, WorkspaceInventory& inventory,
      ScratchpadManager& scratchpads, Hooks hooks
  )
      : m_loop(loop), m_outputs(outputs), m_views(views), m_inventory(inventory), m_scratchpads(scratchpads),
        m_hooks(std::move(hooks)) {}

  WorkspaceDisplacement::~WorkspaceDisplacement() { stop(); }

  void WorkspaceDisplacement::stop() {
    m_loop = nullptr;
    if (m_restoreIdle != nullptr) {
      wl_event_source_remove(m_restoreIdle);
      m_restoreIdle = nullptr;
    }
  }

  const DisplacedHome* WorkspaceDisplacement::homeOf(const View& view) const {
    const auto home = m_homes.find(&view);
    return home != m_homes.end() ? &home->second : nullptr;
  }

  void WorkspaceDisplacement::windowTookRefuge(const View& view, std::shared_ptr<const DisplacedWorkspace> origin) {
    if (homeOf(view) == nullptr) {
      m_homes.emplace(&view, DisplacedHome::at(std::move(origin)));
      scheduleRestore();
    }
  }

  bool WorkspaceDisplacement::windowSettled(const View& view) { return m_homes.erase(&view) != 0; }

  void
  WorkspaceDisplacement::columnExtentRuled(const View& view, std::optional<int> px, std::optional<double> fraction) {
    if (const auto home = m_homes.find(&view); home != m_homes.end()) {
      home->second.pendingNamedScrollingColumnExtentPx = px;
      home->second.pendingNamedScrollingColumnExtent = fraction;
    }
  }

  void WorkspaceDisplacement::evacuate(DesktopOutput& source, DesktopOutput* destination) {
    if (&source == destination) {
      return;
    }
    WorkspaceGroup* group = m_inventory.groupOn(&source);
    if (group != nullptr) {
      rememberSelection(source, *group);
      group->invalidateLaunchReservations();
      // Anonymous windows leave first, so a named workspace going does not shift the positions they remember.
      evacuateAnonymous(source, *group, destination);
      evacuateNamed(source, *group, destination);
    }
    m_scratchpads.moveOutput(&source, destination);
    if (group != nullptr) {
      // A disabled output draws no frame to finish its now-empty layouts.
      group->reconcileDynamic();
      group->flushArrange();
    }
  }

  void WorkspaceDisplacement::rememberSelection(const DesktopOutput& source, const WorkspaceGroup& group) {
    const char* name = source.wlr()->name;
    const Workspace* active = group.active();
    if (active == nullptr || active->home().origin() || name == nullptr) {
      return;
    }
    if (std::ranges::any_of(m_selections, [name](const Selection& selection) {
          return selection.outputName == name;
        })) {
      return;
    }
    m_selections.push_back({
        .outputName = name,
        .workspaceName = active->name(),
        .workspaceIndex = active->index(),
        .workspaceNamed = active->named(),
    });
  }

  std::shared_ptr<const DisplacedWorkspace>
  WorkspaceDisplacement::rememberHomes(Workspace& workspace, const DesktopOutput& output, bool tiledOnly) {
    std::shared_ptr<const DisplacedWorkspace> origin = workspace.home().origin();
    if (!origin) {
      const OutputIdentity identity = output.identity();
      origin = std::make_shared<const DisplacedWorkspace>(DisplacedWorkspace{
          .outputName = std::string(identity.connector),
          .outputMake = std::string(identity.make),
          .outputModel = std::string(identity.model),
          .outputSerial = std::string(identity.serial),
          .workspaceName = workspace.name(),
          .workspaceIndex = workspace.index(),
          .workspaceNamed = workspace.named(),
          .configGeneration = configStore().generation(),
          .layoutModeOverride = workspace.layoutModeOverride(),
          .transferredLayout = workspace.transferred() ? std::make_optional(workspace.layoutConfig()) : std::nullopt,
      });
    }
    const wlr_box outputBox = output.layoutBox();
    const LayoutCapture capture = captureLayout(workspace);
    for (const auto& view : m_views.placementRoots()) {
      if (view->workspace() != &workspace || homeOf(*view) != nullptr) {
        continue;
      }
      const auto member = std::ranges::find_if(capture.members, [view = view.get()](const LayoutMember& entry) {
        return entry.view == view;
      });
      if (tiledOnly && member == capture.members.end()) {
        continue;
      }
      if (view->placement().floating()) {
        view->floatingGeometry().rememberPosition();
      }
      DisplacedHome home = DisplacedHome::at(origin);
      home.ownsNamedScrollingColumnExtent = workspace.extents().owns(view.get());
      home.layoutModeOverride = workspace.layoutModeOverride();
      home.configGeneration = configStore().generation();
      home.layoutProtectionOnly = tiledOnly;
      if (view->placement().floating() && outputBox.width > 0 && outputBox.height > 0) {
        home.floatingOutputPosition = view->floatingGeometry().outputPosition(outputBox);
      }
      if (member != capture.members.end()) {
        home.layoutSnapshot = capture.snapshot;
        home.layoutMember = member->id;
      }
      m_homes.insert_or_assign(view.get(), std::move(home));
    }
    return origin;
  }

  void
  WorkspaceDisplacement::evacuateAnonymous(DesktopOutput& source, WorkspaceGroup& group, DesktopOutput* destination) {
    Workspace* targetWorkspace = destination != nullptr && m_inventory.groupOn(destination) != nullptr
        ? m_inventory.groupOn(destination)->active()
        : nullptr;
    std::vector<View*> leaving;
    for (const auto& view : m_views.placementRoots()) {
      Workspace* workspace = view->workspace();
      if (workspace == nullptr || workspace->group() != &group) {
        continue;
      }
      leaving.push_back(view.get());
    }

    struct EvacuatedWorkspace {
      std::shared_ptr<WorkspaceLaunchAnchor> source;
      std::shared_ptr<const DisplacedWorkspace> origin;
      ResolvedLayoutConfig layout;
      std::optional<LayoutMode> layoutOverride;
      LayoutCapture capture;
      std::vector<View*> views;
      View* focused = nullptr;
    };
    std::vector<EvacuatedWorkspace> workspaces;
    // Capture every source before moving a view. Reservation anchors keep
    // dynamic reconciliation from deleting the batches still being moved.
    for (size_t index = 0; index < group.workspaceCount(); ++index) {
      Workspace* workspace = group.workspaceAt(index);
      if (workspace->named()) {
        continue;
      }
      refreshHomes(*workspace);
      EvacuatedWorkspace batch{
          .source = workspace->reserveForLaunch(),
          .origin = rememberHomes(*workspace, source, false),
          .layout = workspace->layoutConfig(),
          .layoutOverride = workspace->layoutModeOverride(),
          .capture = captureLayout(*workspace),
          .views = {},
          .focused = workspace->focusedView(),
      };
      for (View* view : leaving) {
        if (view->workspace() == workspace) {
          batch.views.push_back(view);
        }
      }
      if (!batch.views.empty()) {
        workspaces.push_back(std::move(batch));
      }
    }

    bool protectedFallback = false;
    for (const EvacuatedWorkspace& batch : workspaces) {
      const bool hasOrdinaryViews =
          std::ranges::any_of(batch.views, [](const View* view) { return !view->placement().pinned(); });
      Workspace* refuge = hasOrdinaryViews ? refugeFor(batch.origin, destination, &source) : targetWorkspace;
      const bool separate = refuge != nullptr && refuge->home().origin() != nullptr;
      const auto hold = refuge != nullptr ? refuge->reserveForLaunch() : nullptr;
      bool capturedLayout = false;
      if (separate) {
        refuge->applyLayoutConfig(batch.layout);
        if (batch.layoutOverride) {
          refuge->overrideLayoutMode(*batch.layoutOverride);
        }
        capturedLayout = batch.capture.snapshot != nullptr
            && refuge->layout().restoreState(*batch.capture.snapshot, batch.capture.members);
      } else if (refuge != nullptr && !protectedFallback) {
        // Only exhausted inventories need to mix with a native workspace.
        // Keep its clean layout available for the existing restore path.
        rememberHomes(*refuge, *refuge->group()->output(), true);
        protectedFallback = true;
      }
      for (View* view : batch.views) {
        // Protected at home until now, and leaving after all.
        if (const auto home = m_homes.find(view); home != m_homes.end()) {
          home->second.layoutProtectionOnly = false;
        }
        const bool floating = view->placement().floating();
        Workspace* target = view->placement().pinned() ? targetWorkspace : refuge;
        view->setWorkspace(target, !capturedLayout || target != refuge);
        if (floating && target != nullptr) {
          view->floatingGeometry().restorePosition(false);
        }
      }
      if (separate) {
        refuge->setFocusedView(batch.focused);
        if (capturedLayout && refuge->scrollingLayout() != nullptr) {
          refuge->scrollingLayout()->restoreSnapshotViewport(
              *batch.capture.snapshot, refuge->scrollViewportExtent(), false
          );
        }
        refuge->markArrange(false);
      }
    }
  }

  void
  WorkspaceDisplacement::evacuateNamed(const DesktopOutput& source, WorkspaceGroup& group, DesktopOutput* destination) {
    // Evacuate named workspaces as whole objects after anonymous indices are captured so their immutable IDs,
    // layouts, tabs, and views survive hotplug without shifting anonymous workspace indices.
    // Names, not pointers: each transfer reconciles the source, which can prune an emptied ephemeral workspace.
    std::vector<std::string> namedWorkspaces;
    for (size_t i = 0; i < group.workspaceCount(); ++i) {
      Workspace* ws = group.workspaceAt(i);
      if (ws->named()) {
        // Detaching earlier entries renumbers the strip. Preserve the original privacy position before that.
        ws->rememberCaptureContext();
        namedWorkspaces.push_back(ws->name());
      }
    }
    for (const std::string& name : namedWorkspaces) {
      Workspace* ws = m_inventory.findByName(name);
      if (ws == nullptr || ws->group() != &group) {
        continue;
      }
      if (!ws->persistent() && !ws->hasViews() && !ws->launchReserved()) {
        continue;
      }
      if (!ws->home().displacedFrom()) {
        ws->home().setDisplacedFrom(source.identity());
      }
      if (destination != nullptr
          && m_inventory.groupOn(destination) != nullptr
          && m_inventory.groupOn(destination)->hasCapacity()) {
        m_inventory.transfer(*ws, *m_inventory.groupOn(destination), WorkspaceTransfer::Evacuate);
      } else if (auto detached = group.detachWorkspace(*ws)) {
        m_inventory.park(std::move(detached));
      }
    }
  }

  void WorkspaceDisplacement::refreshHomes(Workspace& workspace) {
    const auto& origin = workspace.home().origin();
    if (!origin) {
      return;
    }
    const auto belongsToOrigin = [&origin](const DisplacedHome& home) { return sameHome(home, *origin); };
    // An unmapped peer still needs its slot in the original complete snapshot.
    // Otherwise the live temporary layout is authoritative, including edits
    // and new members made while the original output was absent.
    if (std::ranges::any_of(m_views.all(), [this, &belongsToOrigin](const auto& view) {
          const DisplacedHome* home = homeOf(*view);
          return !view->mapped() && home != nullptr && home->layoutSnapshot && belongsToOrigin(*home);
        })) {
      return;
    }
    const LayoutCapture capture = captureLayout(workspace);
    for (const LayoutMember& member : capture.members) {
      View* view = member.view;
      const auto entry = m_homes.find(view);
      if (view == nullptr || !view->mapped() || entry == m_homes.end() || !belongsToOrigin(entry->second)) {
        continue;
      }
      DisplacedHome& home = entry->second;
      home.layoutSnapshot = capture.snapshot;
      home.layoutMember = member.id;
      home.layoutModeOverride = workspace.layoutModeOverride();
      home.configGeneration = configStore().generation();
      home.ownsNamedScrollingColumnExtent = workspace.extents().owns(view);
    }
  }

  Workspace* WorkspaceDisplacement::refugeFor(
      const std::shared_ptr<const DisplacedWorkspace>& home, DesktopOutput* preferred, const DesktopOutput* excluded
  ) {
    const auto onOutput = [&](DesktopOutput* output) -> Workspace* {
      if (output == nullptr
          || output == excluded
          || !output->desktopEnabled()
          || !output->wlr()->enabled
          || m_inventory.groupOn(output) == nullptr) {
        return nullptr;
      }
      return m_inventory.groupOn(output)->displacedDestination(home);
    };
    if (Workspace* workspace = onOutput(preferred)) {
      return workspace;
    }
    for (DesktopOutput* output : m_outputs.all()) {
      if (output != preferred) {
        if (Workspace* workspace = onOutput(output)) {
          return workspace;
        }
      }
    }
    if (preferred != nullptr
        && preferred != excluded
        && preferred->wlr()->enabled
        && m_inventory.groupOn(preferred) != nullptr) {
      kLog.warn(
          "all enabled outputs reached the workspace limit; merging displaced workspace {} from {}",
          home->workspaceName, home->outputName
      );
      return m_inventory.groupOn(preferred)->nativeWorkspace();
    }
    return nullptr;
  }

  void WorkspaceDisplacement::scheduleRestore() {
    if (m_restoreIdle != nullptr || m_loop == nullptr) {
      return;
    }
    m_restoreIdle = wl_event_loop_add_idle(m_loop, onRestoreIdle, this);
    if (m_restoreIdle == nullptr) {
      kLog.error("failed to register displaced window restore idle source");
    }
  }

  void WorkspaceDisplacement::onRestoreIdle(void* data) {
    auto* self = static_cast<WorkspaceDisplacement*>(data);
    self->m_restoreIdle = nullptr;
    self->restore();
  }

  void WorkspaceDisplacement::restore() {
    m_inventory.reconcileDeclared();
    DesktopOutput* fallback = m_outputs.preferred();
    if (fallback == nullptr) {
      return;
    }
    for (DesktopOutput* output : m_outputs.all()) {
      if (WorkspaceGroup* group = m_inventory.groupOn(output)) {
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          refreshHomes(*group->workspaceAt(index));
        }
      }
    }

    size_t restored = 0;
    std::vector<RestoredViewport> viewports;
    const std::vector<View*> displaced = displacedViews();
    for (auto first = displaced.begin(); first != displaced.end();) {
      // By value: restoring the first window clears its home.
      const DisplacedHome home = *homeOf(**first);
      const auto last = std::find_if(std::next(first), displaced.end(), [this, &home](const View* view) {
        const DisplacedHome& candidate = *homeOf(*view);
        return !sameHome(candidate, home) || candidate.layoutProtectionOnly != home.layoutProtectionOnly;
      });
      restored += restoreHome({first, last}, *fallback, viewports);
      first = last;
    }
    restored += m_scratchpads.restoreDisplaced(fallback);
    restored += attachOrphans(*fallback);
    const bool selectionRestored = restoreSelections();

    if (restored > 0) {
      kLog.info("restored {} displaced windows", restored);
      m_hooks.refreshSurfaceScales();
    }
    if (restored > 0 || selectionRestored) {
      m_hooks.refocus();
    }

    // Refocus can reveal another scrolling lane. Reapply the snapshot anchor
    // synchronously while both the snapshot and its surviving views are alive.
    for (const RestoredViewport& restoredViewport : viewports) {
      Workspace* workspace = restoredViewport.workspace;
      if (workspace == nullptr || workspace->layoutMode() != restoredViewport.snapshot->mode()) {
        continue;
      }
      if (ScrollingLayout* scrolling = workspace->scrollingLayout(); scrolling != nullptr) {
        scrolling->restoreSnapshotViewport(
            *restoredViewport.snapshot, workspace->scrollViewportExtent(), restoredViewport.geometryUnchanged
        );
      }
      workspace->markArrange(false);
    }
    if (restored > 0 || selectionRestored) {
      m_hooks.windowsChanged();
    }
  }

  std::vector<View*> WorkspaceDisplacement::displacedViews() const {
    std::vector<View*> displaced;
    for (const auto& entry : m_views.all()) {
      if (homeOf(*entry) != nullptr) {
        displaced.push_back(entry.get());
      }
    }
    const auto homeIsAvailable = [this](const View* view) {
      const DisplacedHome& home = *homeOf(*view);
      DesktopOutput* output = m_outputs.named(home.outputName);
      return output != nullptr && m_inventory.groupOn(output) != nullptr;
    };
    // Available homes go first, before refugees can occupy their layouts.
    // Within an output, resolving and populating numbered workspaces in order
    // lets a dynamic group create workspace N+1 before it is requested.
    std::ranges::sort(displaced, [this, homeIsAvailable](const View* lhs, const View* rhs) {
      const DisplacedHome& left = *homeOf(*lhs);
      const DisplacedHome& right = *homeOf(*rhs);
      const bool leftAvailable = homeIsAvailable(lhs);
      const bool rightAvailable = homeIsAvailable(rhs);
      if (leftAvailable != rightAvailable) {
        return leftAvailable;
      }
      if (leftAvailable && left.layoutProtectionOnly != right.layoutProtectionOnly) {
        return !left.layoutProtectionOnly;
      }
      if (left.outputName != right.outputName) {
        return left.outputName < right.outputName;
      }
      return left.workspaceIndex != right.workspaceIndex ? left.workspaceIndex < right.workspaceIndex
                                                         : left.workspaceName < right.workspaceName;
    });
    return displaced;
  }

  size_t WorkspaceDisplacement::restoreHome(
      std::span<View* const> views, DesktopOutput& fallback, std::vector<RestoredViewport>& viewports
  ) {
    const DisplacedHome groupHome = *homeOf(*views.front());
    size_t restored = 0;
    DesktopOutput* target = m_outputs.named(groupHome.outputName);
    WorkspaceGroup* targetGroup = target != nullptr ? m_inventory.groupOn(target) : nullptr;
    const bool homeAvailable = targetGroup != nullptr;
    Workspace* workspace = nullptr;
    std::shared_ptr<WorkspaceLaunchAnchor> refugeHold;
    if (!homeAvailable) {
      for (View* view : views) {
        if (view->placement().pinned() && view->workspace() == nullptr) {
          view->setWorkspace(m_inventory.groupOn(&fallback)->active());
          view->floatingGeometry().restorePosition(false);
          ++restored;
        }
      }
      const bool needsRefuge = std::ranges::any_of(views, [](const View* view) {
        return !view->placement().pinned() && view->workspace() == nullptr;
      });
      if (!needsRefuge) {
        return restored;
      }
      workspace = groupHome.workspaceOrigin ? refugeFor(groupHome.workspaceOrigin, &fallback)
                                            : m_inventory.groupOn(&fallback)->active();
      if (workspace == nullptr || !workspace->home().origin()) {
        if (workspace != nullptr) {
          for (View* view : views) {
            if (view->workspace() == nullptr) {
              const bool floating = view->placement().floating();
              view->setWorkspace(workspace);
              if (floating) {
                view->floatingGeometry().restorePosition(false);
              }
              ++restored;
            }
          }
        }
        return restored;
      }
      refugeHold = workspace->reserveForLaunch();
      targetGroup = workspace->group();
      target = targetGroup->output();
    } else if (groupHome.workspaceOrigin && groupHome.workspaceOrigin->transferredLayout) {
      workspace = targetGroup->restoreTransferredWorkspace(*groupHome.workspaceOrigin);
    } else if (groupHome.workspaceNamed) {
      workspace = targetGroup->workspaceNamed(groupHome.workspaceName);
    } else {
      if (targetGroup->dynamic()) {
        // A recreated dynamic group starts with its configured names and
        // sentinel. Materialize the saved anonymous position before
        // restoring its surviving windows.
        while (targetGroup->workspaceCount() <= groupHome.workspaceIndex) {
          if (targetGroup->insertDynamicWorkspace(targetGroup->workspaceCount()) == nullptr) {
            break;
          }
        }
      }
      workspace = targetGroup->workspaceAt(groupHome.workspaceIndex);
      if (targetGroup->dynamic() && workspace != nullptr && (workspace->named() || workspace->home().origin())) {
        workspace = targetGroup->insertDynamicWorkspace(groupHome.workspaceIndex);
      }
    }
    if (workspace != nullptr && workspace->home().origin() && homeAvailable) {
      workspace = nullptr;
    }
    const bool selectorMatched = workspace != nullptr;
    if (workspace == nullptr) {
      workspace = targetGroup->nativeWorkspace();
    }
    if (workspace == nullptr) {
      return restored;
    }
    // Restoring a view reconciles the group it leaves, which could prune this destination while it is still empty.
    const std::shared_ptr<WorkspaceLaunchAnchor> destinationHold = workspace->reserveForLaunch();
    struct SnapshotCandidate {
      std::shared_ptr<const LayoutSnapshot> snapshot;
      std::vector<View*> views;
      DisplacedHome representative;
    };
    std::vector<SnapshotCandidate> candidates;
    if (selectorMatched) {
      for (View* view : views) {
        const DisplacedHome& home = *homeOf(*view);
        if (!view->placement().tiled() || home.layoutSnapshot == nullptr) {
          continue;
        }
        auto candidate = std::ranges::find_if(candidates, [&home](const SnapshotCandidate& entry) {
          return entry.snapshot.get() == home.layoutSnapshot.get();
        });
        if (candidate == candidates.end()) {
          candidates.push_back({
              .snapshot = home.layoutSnapshot,
              .views = {},
              .representative = home,
          });
          candidate = std::prev(candidates.end());
        }
        candidate->views.push_back(view);
      }
    }

    SnapshotCandidate* exact = nullptr;
    for (SnapshotCandidate& candidate : candidates) {
      if (exact == nullptr
          || candidate.views.size() > exact->views.size()
          || (candidate.views.size() == exact->views.size()
              && candidate.snapshot->memberCount() > exact->snapshot->memberCount())) {
        exact = &candidate;
      }
    }
    if (exact != nullptr
        && workspace->layoutMode() != exact->snapshot->mode()
        && exact->representative.layoutModeOverride.has_value()
        && *exact->representative.layoutModeOverride == exact->snapshot->mode()
        && exact->representative.configGeneration == configStore().generation()) {
      workspace->overrideLayoutMode(*exact->representative.layoutModeOverride);
    }
    if (exact != nullptr && workspace->layoutMode() != exact->snapshot->mode()) {
      exact = nullptr;
    }
    const bool snapshotMemberIsUnmapped =
        exact != nullptr && std::ranges::any_of(views, [this, exact](const View* view) {
          const DisplacedHome* home = homeOf(*view);
          return !view->mapped() && home != nullptr && home->layoutSnapshot.get() == exact->snapshot.get();
        });

    std::vector<View*> exactViews;
    if (exact != nullptr) {
      for (View* view : exact->views) {
        workspace->rejoin(view, homeOf(*view)->ownsNamedScrollingColumnExtent);
        if (view->workspace() == workspace && view->mapped() && view->placement().tiled()) {
          exactViews.push_back(view);
        }
      }
    }

    if (exact != nullptr && !exactViews.empty()) {
      std::vector<View*> previousOrder;
      for (const Column& column : workspace->layout().columns()) {
        for (View* view : column.views) {
          if (view != nullptr && std::ranges::find(previousOrder, view) == previousOrder.end()) {
            previousOrder.push_back(view);
          }
        }
      }
      for (View* view : previousOrder) {
        if (view->workspace() == workspace && workspace->layout().columnOf(view) >= 0) {
          workspace->layoutDetach(view, false);
        }
      }

      std::vector<LayoutMember> members;
      members.reserve(exactViews.size());
      for (View* view : exactViews) {
        members.push_back({.id = homeOf(*view)->layoutMember, .view = view});
      }
      const bool restoredState = workspace->layout().restoreState(*exact->snapshot, members);
      for (View* view : previousOrder) {
        if (view->workspace() == workspace && view->mapped() && view->placement().tiled()) {
          workspace->layoutAttach(view);
        }
      }
      if (!restoredState) {
        for (View* view : exactViews) {
          if (view->workspace() == workspace && view->mapped() && view->placement().tiled()) {
            workspace->layoutAttach(view);
          }
        }
      } else {
        if (workspace->scrollingLayout() != nullptr) {
          viewports.push_back({
              .snapshot = exact->snapshot,
              .workspace = workspace,
              .geometryUnchanged = exact->representative.configGeneration == configStore().generation(),
          });
        }
        workspace->markArrange(false);
      }
      for (View* view : exactViews) {
        replayColumnExtent(*workspace, *view, *homeOf(*view));
      }
      restored += exactViews.size();
    }

    const bool foreignRefugeesRemain =
        std::ranges::any_of(m_views.all(), [this, &groupHome, workspace](const auto& entry) {
          const DisplacedHome* home = homeOf(*entry);
          return entry->workspace() == workspace && home != nullptr && home->outputName != groupHome.outputName;
        });
    const bool retainLayoutProtection =
        exact != nullptr && exact->representative.layoutProtectionOnly && foreignRefugeesRemain;
    const auto retainHome = [this, exact, retainLayoutProtection, snapshotMemberIsUnmapped, selectorMatched, workspace,
                             homeAvailable](const View* view) {
      const DisplacedHome* home = homeOf(*view);
      if (home == nullptr) {
        return false;
      }
      return !homeAvailable
          || (retainLayoutProtection && home->layoutProtectionOnly)
          || (snapshotMemberIsUnmapped && home->layoutSnapshot.get() == exact->snapshot.get())
          || (!view->mapped()
              && selectorMatched
              && home->layoutSnapshot != nullptr
              && workspace->layoutMode() == home->layoutSnapshot->mode());
    };

    for (View* view : views) {
      if (!homeAvailable && view->placement().pinned()) {
        continue;
      }
      if (std::ranges::find(exactViews, view) != exactViews.end()) {
        if (!retainHome(view)) {
          windowSettled(*view);
        }
        continue;
      }
      const DisplacedHome home = *homeOf(*view);
      const bool floating = view->placement().floating();
      if (!retainHome(view)) {
        windowSettled(*view);
      }
      const bool moved = view->workspace() != workspace;
      if (moved) {
        view->setWorkspace(workspace);
      }
      replayColumnExtent(*workspace, *view, home);
      if (floating && home.floatingOutputPosition && target != nullptr) {
        view->floatingGeometry().restoreOutputPosition(*home.floatingOutputPosition, *target);
      } else if (floating && moved) {
        view->floatingGeometry().restorePosition(true);
      }
      restored += moved ? 1 : 0;
    }
    return restored;
  }

  size_t WorkspaceDisplacement::attachOrphans(const DesktopOutput& fallback) {
    // A fixed-size client can finish mapping while every output is absent. It never had a workspace, so it has no
    // displaced home to restore. Scratchpad entries are intentionally workspace-less; attach every other mapped orphan
    // once an output can own it.
    const WorkspaceGroup* group = m_inventory.groupOn(&fallback);
    if (group == nullptr || group->active() == nullptr) {
      return 0;
    }
    size_t attached = 0;
    for (const auto& view : m_views.placementRoots()) {
      if (view->mapped()
          && view->workspace() == nullptr
          && !m_scratchpads.contains(view.get())
          && view->opening().attachOrphan()) {
        ++attached;
      }
    }
    return attached;
  }

  bool WorkspaceDisplacement::restoreSelections() {
    bool restored = false;
    for (auto selection = m_selections.begin(); selection != m_selections.end();) {
      DesktopOutput* output = m_outputs.named(selection->outputName);
      WorkspaceGroup* group = output != nullptr ? m_inventory.groupOn(output) : nullptr;
      if (group == nullptr) {
        ++selection;
        continue;
      }

      Workspace* workspace = selection->workspaceNamed ? group->workspaceNamed(selection->workspaceName) : nullptr;
      if (!selection->workspaceNamed && group->dynamic()) {
        while (group->workspaceCount() <= selection->workspaceIndex) {
          if (group->insertDynamicWorkspace(group->workspaceCount()) == nullptr) {
            break;
          }
        }
        workspace = group->workspaceAt(selection->workspaceIndex);
        if (workspace != nullptr && (workspace->named() || workspace->home().origin())) {
          Workspace* inserted = group->insertDynamicWorkspace(selection->workspaceIndex);
          workspace = inserted != nullptr ? inserted : group->active();
        }
      }
      if (workspace == nullptr && group->workspaceCount() > 0) {
        workspace = group->workspaceAt(std::min(selection->workspaceIndex, group->workspaceCount() - 1));
      }
      if (workspace != nullptr && workspace->home().origin()) {
        workspace = group->nativeWorkspace();
      }
      if (workspace == nullptr) {
        ++selection;
        continue;
      }
      group->activate(workspace, false);
      selection = m_selections.erase(selection);
      restored = true;
    }
    return restored;
  }

} // namespace umbriel
