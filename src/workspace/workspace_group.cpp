#include "config/config.h"
#include "config/resolve.h"
#include "config/store.h"
#include "core/log.h"
#include "input/cursor.h"
#include "output/output.h"
#include "overview/overview.h"
#include "overview/surface_mirror.h"
#include "scene/effect_registry.h"
#include "server/color_manager.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "wlr.h"
// clang-format on

extern "C" {
#include <umbrielfx/render/effect.h>
}

namespace umbriel {

  namespace {
    constexpr Logger kLog("workspace");

    constexpr uint32_t kWorkspaceCaps = EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE
        | EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_DEACTIVATE;

    constexpr uint32_t kGroupCaps = EXT_WORKSPACE_GROUP_HANDLE_V1_GROUP_CAPABILITIES_CREATE_WORKSPACE;

    bool displacedLayoutCurrent(const DisplacedWorkspace& origin) {
      return origin.transferredLayout ? origin.configGeneration >= configStore().workspaceLayoutGeneration()
                                      : origin.configGeneration == configStore().generation();
    }

    ResolvedLayoutConfig displacedWorkspaceLayout(const DisplacedWorkspace& origin) {
      if (origin.transferredLayout && displacedLayoutCurrent(origin)) {
        return *origin.transferredLayout;
      }
      ResolvedLayoutConfig layout = origin.workspaceNamed
          ? resolveWorkspaceLayout(config(), origin.identity(), origin.workspaceName, origin.workspaceIndex)
          : resolveUnnamedWorkspaceLayout(config(), origin.identity(), origin.workspaceIndex);
      if (displacedLayoutCurrent(origin) && origin.layoutModeOverride) {
        layout.mode = *origin.layoutModeOverride;
      }
      return layout;
    }

    ResolvedLayoutConfig workspaceLayout(const Workspace& workspace, size_t index, bool preserveTransfer = true) {
      if (preserveTransfer && workspace.transferred()) {
        return workspace.layoutConfig();
      }
      if (const auto& origin = workspace.displacedWorkspace()) {
        return displacedWorkspaceLayout(*origin);
      }
      const Output* output = workspace.group()->output();
      if (workspace.named()) {
        const OutputIdentity identity =
            workspace.group()->server()->workspaceLayoutIdentity(workspace.homeOutput(), output);
        return resolveWorkspaceLayout(config(), identity, workspace.name(), index);
      }
      return resolveUnnamedWorkspaceLayout(config(), output->identity(), index);
    }
  } // namespace

  struct WorkspaceGroup::SlideWallpaperMirror {
    WorkspaceGroup* group = nullptr;
    wlr_surface* surface = nullptr;
    wlr_scene_buffer* live = nullptr;
    wl_listener liveDestroy{};
    std::unique_ptr<SurfaceMirror> mirror;
    std::vector<wlr_scene_buffer*> copies;

    ~SlideWallpaperMirror() {
      if (live != nullptr) {
        wl_list_remove(&liveDestroy.link);
        live = nullptr;
      }
    }
  };

  WorkspaceGroup::WorkspaceGroup(Server& server, Output& output) : m_server(&server), m_output(&output) {
    m_server->registerAnimatable(this);
    wlr_ext_workspace_manager_v1* manager = m_server->workspaceManager();
    m_handle = wlr_ext_workspace_group_handle_v1_create(manager, kGroupCaps);
    m_handle->data = this;
    wlr_ext_workspace_group_handle_v1_output_enter(m_handle, m_output->wlr());

    const OutputIdentity identity = m_output->identity();
    m_workspaceAxis = resolveWorkspaceAxis(config(), identity);
    auto resolved = resolveWorkspacesForOutput(config(), identity);
    m_dynamic = resolved.dynamic;
    m_global = resolved.global;
    const size_t count = resolved.workspaces.size();
    m_workspaces.reserve(std::max<size_t>(count, 1));
    for (size_t i = 0; i < count; ++i) {
      const bool persistent = !m_dynamic;
      m_workspaces.push_back(
          createConfiguredWorkspace(std::move(resolved.workspaces[i]), i, WorkspaceOrigin::Anonymous, persistent)
      );
    }
    if (m_workspaces.empty()) {
      // Every enabled output keeps at least one workspace; on `global` outputs this fallback takes a free global number
      // and is replaced once a declared or runtime workspace attaches while it is still empty.
      appendFallbackWorkspace();
    }

    activate(m_workspaces.front().get());
    kLog.info(
        "workspace group for {} with {} workspaces", identity.connector.empty() ? "output" : identity.connector,
        m_workspaces.size()
    );
  }

  WorkspaceGroup::~WorkspaceGroup() {
    m_server->unregisterAnimatable(this);
    slideFinish();
    m_active = nullptr;
    m_previous = nullptr;
    if (m_handle != nullptr && m_output != nullptr && m_output->wlr() != nullptr) {
      wlr_ext_workspace_group_handle_v1_output_leave(m_handle, m_output->wlr());
    }
    m_workspaces.clear();
    m_reservedWorkspaces.clear();
    if (m_handle != nullptr) {
      if (m_handle->data == this) {
        m_handle->data = nullptr;
      }
      wlr_ext_workspace_group_handle_v1_destroy(m_handle);
      m_handle = nullptr;
    }
    m_server->scheduleIpcWorkspacesEvent();
  }
  std::unique_ptr<Workspace> WorkspaceGroup::createConfiguredWorkspace(
      ResolvedWorkspace workspace, size_t index, WorkspaceOrigin origin, bool persistent, std::string homeOutput,
      std::optional<int> order
  ) {
    wlr_ext_workspace_manager_v1* manager = m_server->workspaceManager();
    std::string id = m_server->nextWorkspaceId();
    wlr_ext_workspace_handle_v1* handle = wlr_ext_workspace_handle_v1_create(manager, id.c_str(), kWorkspaceCaps);
    // Group construction and the dynamic append/prepend/insert paths all funnel through here, and the payload is read
    // at idle time, after the caller has pushed the workspace into the list.
    m_server->scheduleIpcWorkspacesEvent();
    return std::make_unique<Workspace>(
        *this, handle, std::move(id), std::move(workspace.name), index, workspace.named, std::move(workspace.layout),
        origin, persistent, std::move(homeOutput), order
    );
  }

  size_t WorkspaceGroup::canonicalInsertIndex(const Workspace& incoming) const {
    if (m_workspaces.empty()) {
      return 0;
    }
    const bool hasLeadingSentinel = m_dynamic
        && config().workspaces.emptyAbove
        && !m_workspaces.front()->named()
        && !m_workspaces.front()->occupied();
    const bool hasTrailingSentinel = m_dynamic
        && !m_workspaces.back()->named()
        && !m_workspaces.back()->occupied()
        && (!hasLeadingSentinel || m_workspaces.size() > 1);
    const size_t start = hasLeadingSentinel ? 1 : 0;
    const size_t end = hasTrailingSentinel ? m_workspaces.size() - 1 : m_workspaces.size();

    if (!incoming.named()) {
      if (m_dynamic) {
        return end;
      }
      return m_active != nullptr ? std::min(m_active->index() + 1, end) : end;
    }

    const std::optional<int> incomingOrder = incoming.order();
    std::optional<size_t> afterPredecessor;
    for (size_t i = start; i < end; ++i) {
      const Workspace* existing = m_workspaces[i].get();
      if (!existing->named()) {
        continue;
      }
      if (incomingOrder && (!existing->order() || *incomingOrder < *existing->order())) {
        return m_dynamic ? afterPredecessor.value_or(i) : i;
      }
      afterPredecessor = i + 1;
    }
    // An occupied anonymous workspace must not push an ordered name beyond its named predecessor.
    return m_dynamic && incomingOrder && afterPredecessor ? *afterPredecessor : end;
  }

  Workspace* WorkspaceGroup::appendDynamicWorkspace() {
    const size_t index = m_workspaces.size();
    std::string name = std::to_string(index + 1);
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, index);
    auto workspace = createConfiguredWorkspace(
        {std::move(name), false, std::move(layout)}, index, WorkspaceOrigin::Anonymous, false
    );
    Workspace* result = workspace.get();
    m_workspaces.push_back(std::move(workspace));
    return result;
  }

  Workspace* WorkspaceGroup::appendFallbackWorkspace() {
    if (!m_global) {
      return appendDynamicWorkspace();
    }
    const int number = m_server->lowestFreeWorkspaceNumber();
    std::string name = std::to_string(number);
    const size_t index = m_workspaces.size();
    ResolvedLayoutConfig layout = resolveWorkspaceLayout(config(), m_output->identity(), name, index);
    auto workspace = createConfiguredWorkspace(
        {std::move(name), true, std::move(layout)}, index, WorkspaceOrigin::Fallback, false, {}, number
    );
    Workspace* result = workspace.get();
    m_workspaces.push_back(std::move(workspace));
    return result;
  }

  bool WorkspaceGroup::replacesFallback() const {
    return m_global && m_active != nullptr && m_active->origin() == WorkspaceOrigin::Fallback && !m_active->occupied();
  }

  Workspace* WorkspaceGroup::prependDynamicWorkspace() {
    const std::string name = "1";
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, 0);
    auto workspace = createConfiguredWorkspace({name, false, std::move(layout)}, 0, WorkspaceOrigin::Anonymous, false);
    Workspace* result = workspace.get();
    m_workspaces.insert(m_workspaces.begin(), std::move(workspace));
    return result;
  }

  void WorkspaceGroup::claimGlobalName(Workspace& workspace) {
    if (!m_global || workspace.named()) {
      return;
    }
    // An empty workspace becomes a fallback; one holding windows becomes a runtime workspace.
    const int number = m_server->lowestFreeWorkspaceNumber();
    workspace.rename(std::to_string(number), workspace.index(), true);
    workspace.updateDeclaration(
        workspace.occupied() ? WorkspaceOrigin::RuntimeNamed : WorkspaceOrigin::Fallback, false, {}, number
    );
  }

  void WorkspaceGroup::refreshWorkspaceMetadata() {
    // Every workspace on a global output carries a global name; this names any left over after a reload switches modes.
    for (const auto& workspace : m_workspaces) {
      claimGlobalName(*workspace);
    }
    // An anonymous workspace is labelled with its position, which `--index` addresses. Only a named workspace in this
    // same strip moves it to the next free label, so one output never shows a label twice and names on other outputs
    // never relabel this one.
    std::vector<std::string> labels;
    labels.reserve(m_workspaces.size());
    for (const auto& workspace : m_workspaces) {
      if (workspace->named()) {
        labels.push_back(workspace->name());
      }
    }
    const auto labelTaken = [&labels](const std::string& label) {
      return std::ranges::find(labels, label) != labels.end();
    };
    for (size_t index = 0; index < m_workspaces.size(); ++index) {
      Workspace* workspace = m_workspaces[index].get();
      const bool named = workspace->named();
      std::string name = named ? workspace->name() : std::to_string(index + 1);
      if (!named) {
        for (size_t candidate = index + 1; labelTaken(name); ++candidate) {
          name = std::to_string(candidate + 1);
        }
        labels.push_back(name);
      }
      ResolvedLayoutConfig layout = workspaceLayout(*workspace, index);
      // Keep a runtime layout switch across structural changes to a dynamic
      // group, while allowing numeric workspace rules to follow the new index.
      if (const std::optional<LayoutMode> overrideMode = workspace->layoutModeOverride()) {
        layout.mode = *overrideMode;
      }
      if (workspace->layoutConfig() != layout) {
        workspace->applyLayoutConfig(std::move(layout));
      }
      if (workspace->name() != name || workspace->index() != index) {
        workspace->rename(name, index, named);
      }
    }
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
  }

  Workspace* WorkspaceGroup::insertDynamicWorkspace(size_t index) {
    if (!m_dynamic || m_output == nullptr || m_output->wlr() == nullptr || storedWorkspaceCount() >= kMaxWorkspaces) {
      return nullptr;
    }
    index = std::min(index, m_workspaces.size());
    const std::string name = std::to_string(index + 1);
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, index);
    auto workspace = createConfiguredWorkspace({name, false, std::move(layout)}, index);
    Workspace* result = workspace.get();
    m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index), std::move(workspace));
    refreshWorkspaceMetadata();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
    }
    return result;
  }

  bool WorkspaceGroup::moveActiveWorkspace(int direction) {
    if (m_active == nullptr || m_workspaces.size() < 2 || direction == 0 || m_output == nullptr) {
      return false;
    }
    const size_t index = m_active->index();
    const auto target = static_cast<std::ptrdiff_t>(index) + direction;
    if (target < 0 || target >= static_cast<std::ptrdiff_t>(m_workspaces.size())) {
      return false;
    }
    if (m_dynamic) {
      if (direction > 0) {
        const bool targetIsTrailingEmpty = static_cast<size_t>(target) == m_workspaces.size() - 1
            && !m_workspaces[static_cast<size_t>(target)]->named()
            && !m_workspaces[static_cast<size_t>(target)]->occupied();
        if (targetIsTrailingEmpty) {
          return false;
        }
      } else if (config().workspaces.emptyAbove) {
        const bool targetIsLeadingEmpty = target == 0 && !m_workspaces[0]->named() && !m_workspaces[0]->occupied();
        if (targetIsLeadingEmpty) {
          return false;
        }
      }
    }
    slideFinish();
    std::swap(m_workspaces[index], m_workspaces[static_cast<size_t>(target)]);
    if (m_dynamic) {
      reconcileDynamic();
      return true;
    }
    refreshWorkspaceMetadata();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
    }
    return true;
  }

  void WorkspaceGroup::reconcileInventory() {
    slideFinish();
    while (!m_reservedWorkspaces.empty()) {
      restoreLaunchWorkspace(*m_reservedWorkspaces.back());
    }
    for (const auto& workspace : m_workspaces) {
      workspace->m_transferred = false;
    }
    const OutputIdentity identity = m_output->identity();
    auto resolvedSet = resolveWorkspacesForOutput(config(), identity);
    m_dynamic = resolvedSet.dynamic;
    m_global = resolvedSet.global;

    if (m_dynamic) {
      for (const auto& workspace : m_workspaces) {
        if (!workspace->named()) {
          workspace->m_persistent = false;
        }
      }
      reconcileDynamic();
      kLog.info(
          "reconciled {} to {} workspaces (0 windows relocated)",
          identity.connector.empty() ? "output" : identity.connector, m_workspaces.size()
      );
      return;
    }

    if (m_global) {
      refreshWorkspaceMetadata();
      if (m_workspaces.empty()) {
        appendFallbackWorkspace();
      }
      reconcileDynamic();
      if (m_active == nullptr && !m_workspaces.empty()) {
        m_active = m_workspaces.front().get();
        m_active->setActive(true);
      }
      refreshWorkspaceMetadata();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onWorkspaceInventoryChanged(this);
      }
      return;
    }

    // Fixed anonymous count (`workspaces = N`): keep all live named workspaces and displaced refuges, and adjust
    // the anonymous workspace count to match `resolvedSet.workspaces.size()`.
    const size_t targetAnon = resolvedSet.workspaces.size();
    std::vector<std::unique_ptr<Workspace>> kept;
    std::vector<std::unique_ptr<Workspace>> existingAnon;
    std::vector<std::unique_ptr<Workspace>> removedAnon;
    for (auto& workspace : m_workspaces) {
      if (workspace->named() || workspace->displacedWorkspace()) {
        kept.push_back(std::move(workspace));
      } else {
        existingAnon.push_back(std::move(workspace));
      }
    }

    std::vector<std::unique_ptr<Workspace>> next;
    next.reserve(kept.size() + targetAnon);
    for (size_t i = 0; i < targetAnon; ++i) {
      if (i < existingAnon.size()) {
        existingAnon[i]->m_persistent = true;
        next.push_back(std::move(existingAnon[i]));
      } else if (next.size() + kept.size() < kMaxWorkspaces) {
        next.push_back(
            createConfiguredWorkspace(std::move(resolvedSet.workspaces[i]), i, WorkspaceOrigin::Anonymous, true)
        );
      }
    }
    for (size_t i = targetAnon; i < existingAnon.size(); ++i) {
      removedAnon.push_back(std::move(existingAnon[i]));
    }
    for (auto& workspace : kept) {
      next.push_back(std::move(workspace));
    }

    const auto survives = [&](const Workspace* workspace) {
      return workspace != nullptr
          && std::ranges::any_of(next, [&](const auto& candidate) { return candidate.get() == workspace; });
    };
    const bool activeSurvives = survives(m_active);
    const bool previousSurvives = survives(m_previous);
    Workspace* replacementActive = activeSurvives ? m_active : nullptr;
    size_t relocatedViews = 0;

    m_workspaces = std::move(next);
    for (const auto& removed : removedAnon) {
      if (removed == nullptr) {
        continue;
      }
      Workspace* fallback = m_workspaces[std::min(removed->index(), m_workspaces.size() - 1)].get();
      if (removed.get() == m_active) {
        removed->setActive(false);
        replacementActive = fallback;
      }
      const std::vector<View*> relocating = removed->allViews();
      for (View* view : relocating) {
        view->setWorkspace(fallback);
        ++relocatedViews;
      }
    }

    if (!previousSurvives) {
      m_previous = nullptr;
    }
    if (!activeSurvives && replacementActive != nullptr) {
      m_active = replacementActive;
      m_active->setActive(true);
    } else if (m_active == nullptr && !m_workspaces.empty()) {
      m_active = m_workspaces.front().get();
      m_active->setActive(true);
    }
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
    removedAnon.clear();
    refreshWorkspaceMetadata();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
    }
    if (relocatedViews > 0 || !activeSurvives) {
      m_server->cursor()->clearConstraint();
      m_server->refocus();
    }
    kLog.info(
        "reconciled {} to {} workspaces ({} windows relocated)",
        identity.connector.empty() ? "output" : identity.connector, m_workspaces.size(), relocatedViews
    );
  }

  void WorkspaceGroup::refreshWorkspaceAxis() {
    const WorkspaceAxis axis = resolveWorkspaceAxis(config(), m_output->identity());
    if (axis == m_workspaceAxis) {
      return;
    }
    // Settle any live slide while the old axis still describes the offsets it installed.
    slideFinish();
    m_workspaceAxis = axis;
  }

  void WorkspaceGroup::refreshLayouts() {
    refreshWorkspaceAxis();
    for (const auto& workspace : m_workspaces) {
      // A config reload reasserts the configured mode, dropping any runtime
      // workspace-set-layout override.
      workspace->clearLayoutModeOverride();
      ResolvedLayoutConfig layout = workspaceLayout(*workspace, workspace->index(), false);
      if (workspace->layoutConfig() != layout) {
        workspace->applyLayoutConfig(std::move(layout));
      } else {
        // Bar text such as title_format and max_tabs moves no box, so no arrange redraws the bars that show it.
        workspace->tabs().sync();
      }
    }
  }

  void WorkspaceGroup::flushArrange() {
    // Indexed, and the bound re-read every step: arrange() reaches the overview and the view animations, and a
    // workspace list that grows or shrinks under an iterator would be a use-after-free rather than a missed arrange.
    for (size_t index = 0; index < m_workspaces.size(); ++index) { // NOLINT(modernize-loop-convert)
      m_workspaces[index]->flushArrange();
    }
    for (Workspace* pad : scratchpadWorkspaces()) {
      pad->flushArrange();
    }
  }

  std::vector<Workspace*> WorkspaceGroup::scratchpadWorkspaces() const {
    std::vector<Workspace*> pads;
    if (const ScratchpadManager* scratchpads = m_server->scratchpadManager()) {
      std::ranges::copy_if(scratchpads->workspaces(), std::back_inserter(pads), [this](const Workspace* pad) {
        return pad->group() == this;
      });
    }
    return pads;
  }

  bool WorkspaceGroup::pruneDisplacedWorkspaces() {
    bool removed = false;
    for (size_t index = m_workspaces.size(); index-- > 0;) {
      Workspace* workspace = m_workspaces[index].get();
      if (!workspace->displacedWorkspace() || workspace->hasViews() || workspace->launchReserved()) {
        continue;
      }
      if (m_active == workspace) {
        auto replacement =
            std::ranges::find_if(m_workspaces, [](const auto& candidate) { return !candidate->displacedWorkspace(); });
        if (replacement == m_workspaces.end()) {
          replacement = std::ranges::find_if(m_workspaces, [workspace](const auto& candidate) {
            return candidate.get() != workspace && (candidate->hasViews() || candidate->launchReserved());
          });
        }
        workspace->setActive(false);
        m_active = replacement != m_workspaces.end() ? replacement->get() : nullptr;
        if (m_active != nullptr) {
          m_active->setActive(true);
        }
      }
      if (m_previous == workspace) {
        m_previous = nullptr;
      }
      m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index));
      removed = true;
      m_server->scheduleIpcWorkspacesEvent();
    }
    return removed;
  }
  bool WorkspaceGroup::pruneEphemeralWorkspaces(Workspace* protect) {
    bool removed = false;
    for (size_t index = m_workspaces.size(); index-- > 0;) {
      if (m_workspaces.size() <= 1) {
        break;
      }
      Workspace* workspace = m_workspaces[index].get();
      if (workspace == m_active
          || workspace == protect
          || workspace->persistent()
          || workspace->displacedWorkspace()
          || std::ranges::any_of(workspace->allViews(), &View::mapped)
          || workspace->hasPendingLaunchView()
          || workspace->launchReserved()) {
        continue;
      }
      // Ephemeral named workspaces (`persistent = false` declared, `--create` runtime, or a global fallback) prune on
      // every output mode.
      if (!workspace->named()) {
        continue;
      }
      if (m_previous == workspace) {
        m_previous = nullptr;
      }
      m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index));
      removed = true;
      m_server->scheduleIpcWorkspacesEvent();
    }
    return removed;
  }

  void WorkspaceGroup::reconcileDynamic(Workspace* protect) {
    if (slideActive()) {
      return;
    }

    std::erase_if(m_reservedWorkspaces, [](const auto& workspace) { return !workspace->launchReserved(); });
    const bool removedTemporary = pruneDisplacedWorkspaces();
    const bool removedEphemeral = pruneEphemeralWorkspaces(protect);
    const auto finishInventoryChange = [this] {
      refreshWorkspaceMetadata();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onWorkspaceInventoryChanged(this);
      }
    };
    if (!m_dynamic) {
      // Every output keeps a workspace: pruning the last refuge or ephemeral workspace leaves the fallback behind.
      if (m_workspaces.empty()) {
        appendFallbackWorkspace();
      }
      if (m_active == nullptr && !m_workspaces.empty()) {
        m_active = m_workspaces.front().get();
        m_active->setActive(true);
      }
      if (removedTemporary || removedEphemeral) {
        finishInventoryChange();
      }
      return;
    }

    const OutputIdentity identity = m_output->identity();
    ResolvedWorkspaceSet resolved = resolveWorkspacesForOutput(config(), identity);
    // Config is committed before reload side effects run. Overview teardown can therefore reach this method while
    // m_dynamic still reflects the old inventory type; leave the transition to reconcileInventory().
    if (!resolved.dynamic) {
      if (removedTemporary || removedEphemeral) {
        finishInventoryChange();
      }
      return;
    }
    const bool emptyAbove = config().workspaces.emptyAbove;
    const size_t minimum = resolveDynamicWorkspaceMinimum(config(), identity);
    Workspace* frontKeeper = nullptr;
    if (emptyAbove && !m_workspaces.empty() && !m_workspaces.front()->named() && !m_workspaces.front()->occupied()) {
      frontKeeper = m_workspaces.front().get();
    }

    // The optional leading empty and the trailing empty are distinct inventory entries, including before the first
    // view maps. A leading empty therefore cannot also serve as the trailing keeper.
    Workspace* activeKeeper = nullptr;
    if (m_active != nullptr && !m_active->named() && !m_active->occupied()) {
      activeKeeper = m_active;
    }
    Workspace* backKeeper = nullptr;
    if (activeKeeper != nullptr && activeKeeper != frontKeeper) {
      const auto active =
          std::ranges::find_if(m_workspaces, [&](const auto& workspace) { return workspace.get() == activeKeeper; });
      const bool substantiveWorkspaceFollows = active != m_workspaces.end()
          && std::ranges::any_of(active + 1, m_workspaces.end(),
                                 [](const auto& workspace) { return workspace->named() || workspace->occupied(); });
      if (!substantiveWorkspaceFollows) {
        backKeeper = activeKeeper;
      }
    }
    if (backKeeper == nullptr
        && !m_workspaces.empty()
        && !m_workspaces.back()->named()
        && !m_workspaces.back()->occupied()
        && m_workspaces.back().get() != frontKeeper) {
      backKeeper = m_workspaces.back().get();
    }

    for (size_t index = m_workspaces.size(); index-- > 0;) {
      // min_workspaces is a floor on the count, not on a position. Pruning runs from the end, so it stops as soon as
      // the group would shrink past the floor and the surviving empties are the lowest-numbered ones.
      if (m_workspaces.size() <= minimum) {
        break;
      }
      Workspace* workspace = m_workspaces[index].get();
      if (!workspace->named()
          && !workspace->displacedWorkspace()
          && std::ranges::none_of(workspace->allViews(), &View::mapped)
          && !workspace->hasPendingLaunchView()
          && workspace != activeKeeper
          && workspace != backKeeper
          && workspace != frontKeeper) {
        if (m_previous == workspace) {
          m_previous = nullptr;
        }
        if (workspace->launchReserved()) {
          wlr_ext_workspace_handle_v1_set_hidden(workspace->handle(), true);
          wlr_ext_workspace_handle_v1_set_group(workspace->handle(), nullptr);
          m_reservedWorkspaces.push_back(std::move(m_workspaces[index]));
        }
        m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index));
        m_server->scheduleIpcWorkspacesEvent();
      }
    }
    // Reuse retained entries before allocating more workspaces to meet the configured floor.
    while (m_workspaces.size() < minimum && !m_reservedWorkspaces.empty()) {
      restoreLaunchWorkspace(*m_reservedWorkspaces.back());
    }
    while (m_workspaces.size() < minimum) {
      backKeeper = appendDynamicWorkspace();
    }
    if ((m_workspaces.empty()
         || m_workspaces.back()->named()
         || m_workspaces.back()->occupied()
         || m_workspaces.back().get() == frontKeeper)
        && storedWorkspaceCount() < kMaxWorkspaces) {
      appendDynamicWorkspace();
    }
    if (emptyAbove && frontKeeper == nullptr && storedWorkspaceCount() < kMaxWorkspaces) {
      prependDynamicWorkspace();
    }

    if (m_active == nullptr && !m_workspaces.empty()) {
      m_active = m_workspaces.front().get();
      m_active->setActive(true);
    }
    finishInventoryChange();
    if (!m_server->unattachedWorkspaces().empty()) {
      m_server->reattachUnattachedWorkspaces();
    }
  }

  bool WorkspaceGroup::reclaimEmptyAnonymousForCapacity() {
    if (hasCapacity()) {
      return true;
    }
    if (!m_dynamic) {
      return false;
    }
    const bool emptyAbove = config().workspaces.emptyAbove;
    // The leading and trailing sentinels are never reclaimed.
    const size_t start = emptyAbove ? 1 : 0;
    const size_t end = m_workspaces.size() > 1 ? m_workspaces.size() - 1 : 0;
    for (size_t i = start; i < end; ++i) {
      Workspace* ws = m_workspaces[i].get();
      if (!ws->named()
          && !ws->displacedWorkspace()
          && !ws->occupied()
          && ws != m_active
          && !ws->launchReserved()
          && !ws->hasPendingLaunchView()) {
        if (m_previous == ws) {
          m_previous = nullptr;
        }
        m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(i));
        refreshWorkspaceMetadata();
        m_server->scheduleIpcWorkspacesEvent();
        return true;
      }
    }
    return false;
  }

  void WorkspaceGroup::restoreLaunchWorkspace(Workspace& workspace) {
    const auto entry = std::ranges::find_if(m_reservedWorkspaces, [&workspace](const auto& candidate) {
      return candidate.get() == &workspace;
    });
    if (entry == m_reservedWorkspaces.end()) {
      return;
    }
    const size_t index = std::min(workspace.index(), m_workspaces.size());
    m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index), std::move(*entry));
    m_reservedWorkspaces.erase(entry);
    refreshWorkspaceMetadata();
    wlr_ext_workspace_handle_v1_set_group(workspace.handle(), m_handle);
    wlr_ext_workspace_handle_v1_set_hidden(workspace.handle(), false);
    m_server->scheduleIpcWorkspacesEvent();
  }

  void WorkspaceGroup::invalidateLaunchReservations() {
    for (const auto& workspace : m_workspaces) {
      workspace->invalidateLaunchReservations();
    }
    m_reservedWorkspaces.clear();
  }

  Workspace* WorkspaceGroup::workspaceAt(size_t index) const {
    if (index >= m_workspaces.size()) {
      return nullptr;
    }
    return m_workspaces[index].get();
  }

  Workspace* WorkspaceGroup::workspaceAtClamped(size_t index) const {
    Workspace* workspace = workspaceAt(index);
    if (workspace == nullptr && m_dynamic && !m_workspaces.empty()) {
      return m_workspaces.back().get();
    }
    return workspace;
  }

  Workspace* WorkspaceGroup::workspaceNamed(std::string_view name) const {
    Workspace* displaced = nullptr;
    bool ambiguous = false;
    for (const auto& entry : m_workspaces) {
      if (entry->named() && entry->name() == name) {
        if (!entry->displacedWorkspace()) {
          return entry.get();
        }
        if (displaced != nullptr) {
          ambiguous = true;
        }
        displaced = entry.get();
      }
    }
    return ambiguous ? nullptr : displaced;
  }

  Workspace* WorkspaceGroup::workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const {
    for (const auto& entry : m_workspaces) {
      if (entry->handle() == handle) {
        return entry.get();
      }
    }
    return nullptr;
  }

  void WorkspaceGroup::beginReveal() {
    if (config().animation.workspaces.style != "reveal") {
      return;
    }
    auto& registry = effectRegistry();
    if (auto* shader = registry.lifecycleEffect(AnimationEvent::Workspaces)) {
      m_slide.reveal = fx_effect_shader_ref(shader);
      m_slide.transition = beginAnimationTransition();
      if (const auto* preset = registry.animationPreset(AnimationEvent::Workspaces)) {
        m_slide.revealPreset = *preset;
      }
    }
  }

  Workspace* WorkspaceGroup::revealIncoming(double progress) const {
    Workspace* incoming = progress < 0 ? m_slide.previous : m_slide.next;
    return progress == 0 && incoming == nullptr ? m_slide.previous : incoming;
  }

  wlr_scene_node* WorkspaceGroup::revealRoot(bool incoming) const {
    auto* workspace = incoming ? revealIncoming(m_slide.progress) : m_slide.base;
    return revealActive() && workspace != nullptr ? &workspace->tileShadowLayer()->node.parent->node : nullptr;
  }

  void WorkspaceGroup::refreshReveal() {
    if (m_slide.reveal == nullptr) {
      return;
    }
    const auto& animation = config().animation;
    if (!animation.enabled || !animation.workspaces.enabled || animation.workspaces.style != "reveal") {
      slideFinish();
      return;
    }
    const double progress = m_slide.progress;
    Workspace* incoming = revealIncoming(progress);
    const float axis = incoming == m_slide.previous ? -1.0F : 1.0F;
    for (Workspace* workspace : {m_slide.base, m_slide.previous, m_slide.next}) {
      if (workspace == nullptr) {
        continue;
      }
      for (auto* tree : {workspace->tileShadowLayer()->node.parent, workspace->fullscreenTree()}) {
        fx_animation_parameters parameters{};
        parameters.progress = static_cast<float>(std::clamp(std::abs(progress), 0.0, 1.0));
        parameters.linear_progress = parameters.progress;
        parameters.direction = workspace == m_slide.base ? -1.0F : 1.0F;
        parameters.transition_id = m_slide.transition.id;
        std::ranges::copy(m_slide.transition.seed, parameters.random_seed);
        if (m_slide.revealPreset) {
          auto& registry = effectRegistry();
          registry.fillTimeUniforms(parameters, registry.clockSeconds(), *m_slide.revealPreset, m_slide.reveal);
        }
        if (auto* direction = fx_parameters_add_uniform(&parameters, "umbriel_workspace_axis", FX_UNIFORM_VEC2, 1)) {
          direction->floats[0] = m_workspaceAxis == WorkspaceAxis::Horizontal ? axis : 0.0F;
          direction->floats[1] = m_workspaceAxis == WorkspaceAxis::Vertical ? axis : 0.0F;
        }
        wlr_scene_node_set_animation(&tree->node, FX_SLOT_WORKSPACES, m_slide.reveal, &parameters);
        if (!wlr_scene_node_set_animation_isolation(&tree->node, FX_SLOT_WORKSPACES, workspace)) {
          abandonReveal();
          return;
        }
      }
    }
  }

  void WorkspaceGroup::cancelReveal() {
    if (m_slide.reveal != nullptr) {
      slideFinish();
    }
  }

  void WorkspaceGroup::abandonReveal() {
    if (m_slide.reveal != nullptr) {
      for (Workspace* workspace : {m_slide.base, m_slide.previous, m_slide.next}) {
        if (workspace != nullptr) {
          wlr_scene_node_set_animation(
              &workspace->tileShadowLayer()->node.parent->node, FX_SLOT_WORKSPACES, nullptr, nullptr
          );
          wlr_scene_node_set_animation(&workspace->fullscreenTree()->node, FX_SLOT_WORKSPACES, nullptr, nullptr);
        }
      }
      fx_effect_shader_unref(m_slide.reveal);
      m_slide.reveal = nullptr;
      m_slide.revealPreset.reset();
      slideApply(m_slide.progress);
    }
  }

  namespace {
    struct SlideWallpaperSource {
      wlr_surface* surface = nullptr;
      wlr_scene_buffer* live = nullptr;
      wlr_scene_node* policySource = nullptr;
      int x = 0;
      int y = 0;
      int width = 0;
      int height = 0;
    };

    void collectSlideWallpaperSources(
        wlr_scene_tree* tree, int offsetX, int offsetY, wlr_scene_node* policySource,
        std::vector<SlideWallpaperSource>& out
    ) {
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &tree->children, link) {
        if (!child->enabled) {
          continue;
        }
        wlr_scene_node* sourceNode = policySource != nullptr ? policySource : child;
        if (child->type == WLR_SCENE_NODE_TREE) {
          collectSlideWallpaperSources(
              wlr_scene_tree_from_node(child), offsetX + child->x, offsetY + child->y, sourceNode, out
          );
          continue;
        }
        if (child->type != WLR_SCENE_NODE_BUFFER) {
          continue;
        }
        wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(child);
        wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
        if (sceneSurface == nullptr || sceneSurface->surface == nullptr || sceneSurface->surface->buffer == nullptr) {
          continue;
        }
        int width = 0;
        int height = 0;
        wlr_scene_surface_get_size(sceneSurface, &width, &height);
        if (width <= 0 || height <= 0) {
          width = sceneSurface->surface->current.width;
          height = sceneSurface->surface->current.height;
        }
        if (width <= 0 || height <= 0) {
          continue;
        }
        out.push_back({
            .surface = sceneSurface->surface,
            .live = buffer,
            .policySource = sourceNode,
            .x = offsetX + child->x,
            .y = offsetY + child->y,
            .width = width,
            .height = height,
        });
      }
    }
  } // namespace

  void WorkspaceGroup::onSlideWallpaperCommit(void* owner) {
    auto* entry = static_cast<SlideWallpaperMirror*>(owner);
    if (entry == nullptr || entry->group == nullptr || entry->mirror == nullptr || entry->surface == nullptr) {
      return;
    }
    entry->mirror->sync(entry->live, entry->group->m_server->colorManager());
    int width = 0;
    int height = 0;
    if (wlr_scene_surface* sceneSurface =
            entry->live != nullptr ? wlr_scene_surface_try_from_buffer(entry->live) : nullptr) {
      wlr_scene_surface_get_size(sceneSurface, &width, &height);
    }
    if (width <= 0 || height <= 0) {
      width = entry->surface->current.width;
      height = entry->surface->current.height;
    }
    if (width > 0 && height > 0) {
      for (wlr_scene_buffer* copy : entry->copies) {
        wlr_scene_buffer_set_dest_size(copy, width, height);
        if (entry->live != nullptr) {
          wlr_scene_buffer_set_opacity(copy, entry->live->opacity);
        }
      }
    }
  }

  void WorkspaceGroup::onSlideWallpaperDestroy(void* owner) {
    auto* entry = static_cast<SlideWallpaperMirror*>(owner);
    if (entry == nullptr || entry->group == nullptr) {
      return;
    }
    WorkspaceGroup* group = entry->group;
    std::erase_if(group->m_slide.wallpaperMirrors, [entry](const auto& item) { return item.get() == entry; });
    if (group->m_slide.wallpaperMirrors.empty()) {
      group->endSlideWallpaper();
    }
  }

  void WorkspaceGroup::beginSlideWallpaper() {
    endSlideWallpaper();
    if (m_slide.reveal != nullptr
        || !config().animation.workspaces.slideWallpaper
        || m_output == nullptr
        || m_output->wlr() == nullptr) {
      return;
    }
    wlr_scene_tree* bgLayer = m_output->layerTree(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND);
    if (bgLayer == nullptr || !bgLayer->node.enabled) {
      return;
    }
    std::vector<SlideWallpaperSource> sources;
    collectSlideWallpaperSources(bgLayer, 0, 0, nullptr, sources);
    if (sources.empty()) {
      return;
    }
    int physicalWidth = 0;
    int physicalHeight = 0;
    wlr_output_transformed_resolution(m_output->wlr(), &physicalWidth, &physicalHeight);
    if (physicalWidth <= 0 || physicalHeight <= 0) {
      return;
    }
    const wlr_box layerArea{
        .x = 0,
        .y = 0,
        .width = static_cast<int>(std::ceil(static_cast<double>(physicalWidth) / m_output->wlr()->scale)),
        .height = static_cast<int>(std::ceil(static_cast<double>(physicalHeight) / m_output->wlr()->scale)),
    };
    m_slide.wallpaperRoot =
        wlr_scene_tree_create(m_server->sceneRoots().shellLayer(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND));
    if (m_slide.wallpaperRoot == nullptr) {
      return;
    }
    wlr_scene_node_set_position(&m_slide.wallpaperRoot->node, bgLayer->node.x, bgLayer->node.y);
    wlr_scene_tree_set_clip(m_slide.wallpaperRoot, &layerArea);
    m_slide.wallpaperBase = wlr_scene_tree_create(m_slide.wallpaperRoot);
    if (m_slide.previous != nullptr) {
      m_slide.wallpaperPrevious = wlr_scene_tree_create(m_slide.wallpaperRoot);
    }
    if (m_slide.next != nullptr) {
      m_slide.wallpaperNext = wlr_scene_tree_create(m_slide.wallpaperRoot);
    }
    if (m_slide.wallpaperBase == nullptr) {
      endSlideWallpaper();
      return;
    }
    m_slide.wallpaperMirrors.reserve(sources.size());
    for (const SlideWallpaperSource& source : sources) {
      auto entry = std::make_unique<SlideWallpaperMirror>();
      entry->group = this;
      entry->surface = source.surface;
      entry->live = source.live;
      if (entry->live != nullptr) {
        entry->liveDestroy.notify = [](wl_listener* listener, void* /*data*/) {
          SlideWallpaperMirror* mirror = nullptr;
          mirror = wl_container_of(listener, mirror, liveDestroy);
          wl_list_remove(&mirror->liveDestroy.link);
          mirror->live = nullptr;
        };
        wl_signal_add(&entry->live->node.events.destroy, &entry->liveDestroy);
      }
      entry->mirror = std::make_unique<SurfaceMirror>(
          source.surface, SurfaceMirrorOwner{onSlideWallpaperCommit, onSlideWallpaperDestroy, entry.get()}
      );
      for (wlr_scene_tree* slot : {m_slide.wallpaperBase, m_slide.wallpaperPrevious, m_slide.wallpaperNext}) {
        if (slot == nullptr) {
          continue;
        }
        wlr_scene_buffer* copy = entry->mirror->addCopy(slot);
        if (copy == nullptr) {
          continue;
        }
        wlr_scene_node_set_position(&copy->node, source.x, source.y);
        wlr_scene_buffer_set_dest_size(copy, source.width, source.height);
        wlr_scene_buffer_set_opacity(copy, source.live->opacity);
        if (source.policySource != nullptr) {
          static_cast<void>(umbrielfx_scene_node_share_capture_policy(&copy->node, source.policySource));
        }
        entry->copies.push_back(copy);
      }
      entry->mirror->sync(source.live, m_server->colorManager());
      m_slide.wallpaperMirrors.push_back(std::move(entry));
    }
    wlr_scene_node_set_enabled(&bgLayer->node, false);
    m_slide.wallpaperHidLayer = true;
  }

  void WorkspaceGroup::updateSlideWallpaper(double progress) {
    if (m_slide.wallpaperRoot == nullptr) {
      return;
    }
    const double extent = m_slide.extent;
    const bool horizontal = m_workspaceAxis == WorkspaceAxis::Horizontal;
    const auto placeSlot = [horizontal, extent](wlr_scene_tree* slot, double displacement) {
      if (slot == nullptr) {
        return;
      }
      const bool visible = std::abs(displacement) < extent;
      wlr_scene_node_set_enabled(&slot->node, visible);
      if (!visible) {
        return;
      }
      const double dx = horizontal ? displacement : 0.0;
      const double dy = horizontal ? 0.0 : displacement;
      const int ix = static_cast<int>(std::lround(dx));
      const int iy = static_cast<int>(std::lround(dy));
      wlr_scene_node_set_position(&slot->node, ix, iy);
      static_cast<void>(wlr_scene_node_set_fractional_transform(&slot->node, dx - ix, dy - iy, 1.0, 1.0));
    };
    placeSlot(m_slide.wallpaperBase, -progress * extent);
    placeSlot(m_slide.wallpaperNext, (1.0 - progress) * extent);
    placeSlot(m_slide.wallpaperPrevious, (-1.0 - progress) * extent);
  }

  void WorkspaceGroup::endSlideWallpaper() {
    m_slide.wallpaperMirrors.clear();
    if (m_slide.wallpaperRoot != nullptr) {
      wlr_scene_node_destroy(&m_slide.wallpaperRoot->node);
      m_slide.wallpaperRoot = nullptr;
      m_slide.wallpaperBase = nullptr;
      m_slide.wallpaperPrevious = nullptr;
      m_slide.wallpaperNext = nullptr;
    }
    if (m_slide.wallpaperHidLayer && m_output != nullptr) {
      if (wlr_scene_tree* bgLayer = m_output->layerTree(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND)) {
        wlr_scene_node_set_enabled(&bgLayer->node, true);
      }
    }
    m_slide.wallpaperHidLayer = false;
  }

  void WorkspaceGroup::slideFinish() {
    endSlideWallpaper();
    abandonReveal();
    m_slideAnim.snap(0.0);
    if (m_slide.base != nullptr) {
      m_slide.base->endSwitchTransition();
    }
    if (m_slide.previous != nullptr) {
      m_slide.previous->endSwitchTransition();
    }
    if (m_slide.next != nullptr) {
      m_slide.next->endSwitchTransition();
    }
    if (m_active != nullptr && m_active->switchTransitionActive()) {
      m_active->endSwitchTransition();
    }
    m_slide = {};
  }

  bool WorkspaceGroup::slideBegin(bool includePrev, bool includeNext, bool skipEmpty) {
    if (m_active == nullptr) {
      return false;
    }
    wlr_box box{};
    wlr_output_layout_get_box(m_server->outputLayout(), m_output->wlr(), &box);
    const double extent = m_workspaceAxis == WorkspaceAxis::Horizontal ? box.width : box.height;
    if (extent <= 0) {
      return false;
    }
    // A workspace swipe on a scratchpad's output takes the scratchpad away, as a workspace switch does.
    if (ScratchpadManager* scratchpads = m_server->scratchpadManager();
        scratchpads != nullptr && !scratchpads->stickyOn(m_output)) {
      scratchpads->dismissOn(m_output);
    }
    const size_t idx = m_active->index();
    Workspace* previous = nullptr;
    Workspace* next = nullptr;
    if (includePrev) {
      for (size_t index = idx; index > 0;) {
        Workspace* candidate = workspaceAt(--index);
        if (!skipEmpty || candidate->hasViews()) {
          previous = candidate;
          break;
        }
      }
    }
    if (includeNext) {
      for (size_t index = idx + 1; index < workspaceCount(); ++index) {
        Workspace* candidate = workspaceAt(index);
        if (!skipEmpty || candidate->hasViews()) {
          next = candidate;
          break;
        }
      }
    }
    // A settle still running between neighbours is heading for a whole step, so where it is on screen minus that step
    // is where it sits relative to the workspace that is now active. A gesture that starts now carries on from there
    // rather than snapping the slide to the end of the animation first. A settle from a workspace that is not one of
    // the new slide's neighbours has something on screen the gesture cannot show, so that one snaps.
    const bool carry =
        m_slide.base != nullptr && (m_slide.base == m_active || m_slide.base == previous || m_slide.base == next);
    const double start = carry ? m_slideAnim.current() - m_slideAnim.target() : 0.0;
    slideFinish();
    m_slide.base = m_active;
    beginReveal();
    m_slide.extent = extent;
    m_slide.progress = start;
    m_slide.previous = previous;
    m_slide.next = next;
    m_slide.base->beginSwitchTransition();
    if (m_slide.previous != nullptr) {
      m_slide.previous->beginSwitchTransition();
      m_slide.previous->showSwitchViews();
      m_slide.previous->arrange(false);
    }
    if (m_slide.next != nullptr) {
      m_slide.next->beginSwitchTransition();
      m_slide.next->showSwitchViews();
      m_slide.next->arrange(false);
    }
    beginSlideWallpaper();
    slideApply(start);
    return true;
  }

  void WorkspaceGroup::slideApply(double progress) {
    m_slide.progress = progress;
    const double extent = m_slide.extent;
    // Increasing workspace index moves outgoing content toward negative coordinates
    // on the group's axis; the other coordinate stays at rest.
    const bool horizontal = m_workspaceAxis == WorkspaceAxis::Horizontal;
    const Workspace* incoming = m_slide.reveal != nullptr ? revealIncoming(progress) : nullptr;
    const auto offset = [&](Workspace* workspace, double displacement) {
      if (m_slide.reveal != nullptr && (workspace == m_slide.base || workspace == incoming)) {
        displacement = 0.0;
      }
      workspace->setSlideOffset(horizontal ? displacement : 0.0, horizontal ? 0.0 : displacement);
    };
    offset(m_slide.base, -progress * extent);
    if (m_slide.next != nullptr) {
      offset(m_slide.next, (1.0 - progress) * extent);
    }
    if (m_slide.previous != nullptr) {
      offset(m_slide.previous, (-1.0 - progress) * extent);
    }
    updateSlideWallpaper(progress);
    wlr_output_schedule_frame(m_output->wlr());
  }

  void WorkspaceGroup::slideSettle(int delta, double velocity) {
    Workspace* target = nullptr;
    if (delta < 0) {
      target = m_slide.previous;
    } else if (delta > 0) {
      target = m_slide.next;
    }
    if (target == nullptr) {
      delta = 0;
      target = m_slide.base;
    }
    if (target != m_active) {
      m_previous = m_active;
      m_active->setActive(false);
      m_active = target;
      m_active->setActive(true);
      if (m_previous != nullptr) {
        m_previous->showSwitchViews();
      }
      Workspace* unused = (delta > 0) ? m_slide.previous : m_slide.next;
      if (unused != nullptr) {
        unused->endSwitchTransition();
      }
    }
    kLog.debug("slide workspace {} → {} on {}", m_slide.base->name(), target->name(), m_output->wlr()->name);
    const auto& animation = config().animation;
    const auto& workspaces = animation.workspaces;
    if (!animation.enabled || !workspaces.enabled) {
      m_slideAnim.snap(delta);
      slideApply(delta);
      slideFinish();
      reconcileDynamic();
      return;
    }
    m_slideAnim.snap(m_slide.progress);
    if (workspaces.curve.easing == Easing::Spring) {
      // A spring carries the release speed, so the slide keeps moving the way the fingers were instead of stopping
      // dead at the release and starting over from rest.
      m_slideAnim.settleSpring(static_cast<double>(delta), workspaces.curve.spring, velocity);
    } else {
      m_slideAnim.retarget(static_cast<double>(delta), workspaces.durationMs, workspaces.curve);
    }
    wlr_output_schedule_frame(m_output->wlr());
  }

  bool WorkspaceGroup::tickAnimations(double nowMsec) {
    const bool ticked = m_slideAnim.tick(nowMsec);
    if (ticked && m_slideAnim.animating() && m_slideAnim.curve().easing == Easing::Spring) {
      // One step is `extent` logical pixels, so a spring that can no longer move a physical pixel has landed: end it
      // now rather than letting it creep at amplitudes the pixel grid rounds away.
      static_cast<void>(m_slideAnim.finishSpringTail(m_slide.extent * m_output->wlr()->scale));
    }
    if (config().animation.workspaces.style == "slide") {
      bindAnimationEffect(&m_output->viewRoot()->node, AnimationEvent::Workspaces, m_slideAnim);
    } else {
      wlr_scene_node_set_animation(&m_output->viewRoot()->node, FX_SLOT_WORKSPACES, nullptr, nullptr);
    }
    bool active = false;
    if (ticked) {
      slideApply(m_slideAnim.current());
      if (m_slideAnim.animating()) {
        active = true;
      } else {
        slideFinish();
        reconcileDynamic();
      }
    }
    // After reconcileDynamic, which may have dropped an emptied workspace.
    for (const auto& workspace : m_workspaces) {
      active = workspace->tickLayoutMotion(nowMsec) || active;
    }
    for (Workspace* pad : scratchpadWorkspaces()) {
      active = pad->tickLayoutMotion(nowMsec) || active;
    }
    return active;
  }

  bool WorkspaceGroup::hasActiveAnimations() const {
    return m_slideAnim.animating()
        || std::ranges::any_of(m_workspaces, [](const auto& workspace) { return workspace->layoutMotionActive(); })
        || std::ranges::any_of(scratchpadWorkspaces(), &Workspace::layoutMotionActive);
  }

  void WorkspaceGroup::activate(Workspace* workspace, bool animate) {
    if (workspace == nullptr || workspace->group() != this || workspace->scratchpad()) {
      return;
    }
    restoreLaunchWorkspace(*workspace);
    if (m_active == workspace) {
      return;
    }
    slideFinish();
    Overview* overview = m_server->overview();
    const bool overviewActive = overview != nullptr && overview->active();
    // The real trees are hidden while overview runs: the filmstrip scroll is
    // the transition, so never start a slide underneath it.
    const bool doAnimate = animate
        && config().animation.enabled
        && config().animation.workspaces.enabled
        && m_active != nullptr
        && !m_server->sessionLocked()
        && !overviewActive;
    if (!doAnimate) {
      if (m_active != nullptr) {
        m_previous = m_active;
        m_active->setActive(false);
      }
      m_active = workspace;
      m_active->setActive(true);
      kLog.debug("activate workspace {} on {}", m_active->name(), m_output->wlr()->name);
      if (overviewActive) {
        overview->onWorkspaceActivated(this);
      }
      reconcileDynamic();
      return;
    }
    wlr_box box{};
    wlr_output_layout_get_box(m_server->outputLayout(), m_output->wlr(), &box);
    const double extent = m_workspaceAxis == WorkspaceAxis::Horizontal ? box.width : box.height;
    if (extent <= 0) {
      m_previous = m_active;
      m_active->setActive(false);
      m_active = workspace;
      m_active->setActive(true);
      reconcileDynamic();
      return;
    }
    const int sign = workspace->index() > m_active->index() ? 1 : -1;
    m_slide.base = m_active;
    beginReveal();
    m_slide.extent = extent;
    m_slide.progress = 0;
    if (sign > 0) {
      m_slide.next = workspace;
    } else {
      m_slide.previous = workspace;
    }
    m_slide.base->beginSwitchTransition();
    workspace->beginSwitchTransition();
    beginSlideWallpaper();
    slideApply(0.0);
    slideSettle(sign);
  }

  void WorkspaceGroup::select(Workspace* workspace) {
    if (workspace == nullptr || workspace->group() != this) {
      return;
    }
    m_server->syncFocusedWorkspace();
    Workspace* selected = workspace;
    // back_and_forth applies only to the workspace you are on: the active one on the pointer output. Selecting a
    // workspace another output already shows just brings focus there. The way back stays on this output: the
    // session-wide last workspace counts only when it is here, so it can never switch another output's workspace.
    if (m_active == workspace
        && config().workspaces.backAndForth
        && m_output != nullptr
        && m_output == m_server->outputFromWlr(m_server->preferredOutput())) {
      Workspace* last = m_server->lastFocusedWorkspace();
      if (last != nullptr && last != workspace && last->group() == this) {
        selected = last;
      } else if (m_previous != nullptr && m_previous != m_active) {
        selected = m_previous;
      }
    }
    // A scratchpad covers the workspace it was shown over, so switching away from it closes it unless it is sticky.
    if (ScratchpadManager* scratchpads = m_server->scratchpadManager();
        scratchpads != nullptr && selected != m_active && !scratchpads->stickyOn(m_output)) {
      scratchpads->dismissOn(m_output);
    }
    activate(selected);
    m_server->recordFocusedWorkspace(selected);
    m_server->cursor()->clearConstraint();
    m_server->refocus(m_output);
    m_server->cursor()->refocusAfterSceneChange();
  }

  void WorkspaceGroup::deactivate(Workspace* workspace) {
    if (workspace == nullptr || m_active != workspace) {
      return;
    }
    Workspace* fallback = workspaceAt(0);
    if (fallback == workspace) {
      fallback = workspaceAt(1);
    }
    if (fallback != nullptr) {
      activate(fallback, false);
      m_server->cursor()->clearConstraint();
      m_server->refocus(m_output);
      return;
    }
    m_active->setActive(false);
    m_active = nullptr;
    m_server->cursor()->clearConstraint();
    m_server->refocus(m_output);
  }

  Workspace* WorkspaceGroup::createWorkspace(const char* name) {
    if (name != nullptr && *name != '\0') {
      if (Workspace* existing = m_server->findWorkspaceByName(name)) {
        return existing;
      }
      std::optional<int> order;
      if (const auto index = workspaceSelectorIndex(name)) {
        order = static_cast<int>(*index);
      }
      return createNamedWorkspace(name, WorkspaceOrigin::RuntimeNamed, false, {}, order);
    }
    if (!m_dynamic) {
      return nullptr;
    }
    const auto empty = std::ranges::find_if(m_workspaces.rbegin(), m_workspaces.rend(), [](const auto& workspace) {
      return !workspace->displacedWorkspace() && !workspace->named() && !workspace->occupied();
    });
    if (empty != m_workspaces.rend()) {
      kLog.debug("using empty dynamic workspace for create request on {}", m_output->wlr()->name);
      return empty->get();
    }
    return insertDynamicWorkspace(m_workspaces.size());
  }

  Workspace* WorkspaceGroup::createNamedWorkspace(
      std::string name, WorkspaceOrigin origin, bool persistent, std::string homeOutput, std::optional<int> order,
      std::string* error
  ) {
    if (m_output == nullptr || m_output->wlr() == nullptr) {
      if (error != nullptr) {
        *error = "output is unavailable";
      }
      return nullptr;
    }
    if (storedWorkspaceCount() >= kMaxWorkspaces) {
      if (error != nullptr) {
        *error = "output workspace limit reached";
      }
      return nullptr;
    }
    if (m_server->findWorkspaceByName(name) != nullptr) {
      if (error != nullptr) {
        *error = "workspace already exists: " + name;
      }
      return nullptr;
    }
    ResolvedLayoutConfig layout = resolveWorkspaceLayout(
        config(), m_server->workspaceLayoutIdentity(homeOutput, m_output), name, m_workspaces.size()
    );
    auto workspace = createConfiguredWorkspace(
        {std::move(name), true, std::move(layout)}, m_workspaces.size(), origin, persistent, std::move(homeOutput),
        order
    );
    const size_t insertIndex = canonicalInsertIndex(*workspace);
    Workspace* result = workspace.get();
    m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(insertIndex), std::move(workspace));
    // If this is a global output holding only its empty fallback, switch active to the new workspace so the fallback
    // can be pruned cleanly.
    if (replacesFallback() && m_workspaces.size() > 1) {
      Workspace* oldFallback = m_active;
      oldFallback->setActive(false);
      m_active = result;
      m_active->setActive(true);
      if (m_previous == oldFallback) {
        m_previous = nullptr;
      }
    }
    refreshWorkspaceMetadata();
    reconcileDynamic(result);
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
    }
    return result;
  }

  Workspace* WorkspaceGroup::adoptWorkspace(std::unique_ptr<Workspace> workspace, bool activateAdopted) {
    if (workspace == nullptr
        || m_output == nullptr
        || m_output->wlr() == nullptr
        || storedWorkspaceCount() >= kMaxWorkspaces) {
      return nullptr;
    }
    slideFinish();
    Workspace* result = workspace.get();
    claimGlobalName(*result);
    const size_t insertIndex = canonicalInsertIndex(*result);
    m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(insertIndex), std::move(workspace));
    result->attachToGroup(*this, insertIndex);
    const bool replacingFallback = replacesFallback() && m_workspaces.size() > 1;
    if (activateAdopted || replacingFallback || m_active == nullptr) {
      if (m_active != nullptr) {
        if (!replacingFallback) {
          m_previous = m_active;
        }
        m_active->setActive(false);
      }
      m_active = result;
      m_active->setActive(true);
    }
    refreshWorkspaceMetadata();
    reconcileDynamic(result);
    m_output->updateVrr();
    m_output->updateHdr();
    wlr_output_schedule_frame(m_output->wlr());
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
      for (View* view : result->allViews()) {
        overview->onViewWorkspaceChanged(view);
      }
    }
    return result;
  }

  std::unique_ptr<Workspace> WorkspaceGroup::detachWorkspace(Workspace& workspace) {
    const auto entry = std::ranges::find_if(m_workspaces, [&workspace](const auto& candidate) {
      return candidate.get() == &workspace;
    });
    if (entry == m_workspaces.end()) {
      return nullptr;
    }
    slideFinish();
    const size_t sourceIndex = static_cast<size_t>(entry - m_workspaces.begin());
    auto detached = std::move(*entry);
    m_workspaces.erase(entry);
    if (m_active == &workspace) {
      m_active = !m_workspaces.empty() ? m_workspaces[sourceIndex > 0 ? sourceIndex - 1 : 0].get() : nullptr;
      if (m_active != nullptr) {
        m_active->setActive(true);
        m_active->adoptPinnedViews(workspace);
      }
    }
    if (m_previous == &workspace || m_previous == m_active) {
      m_previous = nullptr;
    }
    detached->detachFromGroup();
    refreshWorkspaceMetadata();
    return detached;
  }

  bool WorkspaceGroup::transferTo(
      Workspace& source, WorkspaceGroup& destination, std::string* error, bool clearDisplaced, bool activateDestination
  ) {
    const auto reject = [error](const char* message) {
      if (error != nullptr) {
        *error = message;
      }
      return false;
    };
    if (source.group() != this || source.scratchpad()) {
      return reject("no workspace to transfer");
    }
    if (&destination == this) {
      return true;
    }
    if (destination.storedWorkspaceCount() >= kMaxWorkspaces) {
      return reject("output workspace limit reached");
    }
    Workspace* workspace = &source;
    slideFinish();
    destination.slideFinish();
    // The live position, not the cached index: a caller may transfer again before metadata is refreshed.
    const auto entry =
        std::ranges::find_if(m_workspaces, [workspace](const auto& candidate) { return candidate.get() == workspace; });
    if (entry == m_workspaces.end()) {
      return reject("no workspace to transfer");
    }
    const size_t sourceIndex = static_cast<size_t>(entry - m_workspaces.begin());
    destination.claimGlobalName(*workspace);
    const size_t destinationIndex = destination.canonicalInsertIndex(*workspace);
    workspace->setActive(false);
    // Every output retains a workspace, including a fixed or global inventory whose last member leaves. The fallback
    // is added while the leaving workspace still claims its name, so a global fallback never takes that number.
    if (m_workspaces.size() == 1) {
      appendFallbackWorkspace();
    }
    auto moving = std::move(m_workspaces[sourceIndex]);
    m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(sourceIndex));
    if (m_active == workspace) {
      // The source shows the workspace it showed before, else the leaving workspace's neighbour.
      const bool previousRemains = m_previous != nullptr
          && m_previous != workspace
          && std::ranges::any_of(m_workspaces, [this](const auto& candidate) { return candidate.get() == m_previous; });
      m_active = previousRemains ? m_previous : m_workspaces[sourceIndex > 0 ? sourceIndex - 1 : 0].get();
    }
    if (m_previous == workspace || m_previous == m_active) {
      m_previous = nullptr;
    }
    m_active->setActive(true);
    // The moving workspace has already left the inventory, so activation did not see its pinned windows.
    m_active->adoptPinnedViews(*workspace);

    if (clearDisplaced) {
      workspace->clearDisplacedFrom();
    }
    destination.m_workspaces.insert(
        destination.m_workspaces.begin() + static_cast<std::ptrdiff_t>(destinationIndex), std::move(moving)
    );
    workspace->transferTo(destination, destinationIndex);
    const bool replaceFallback = destination.replacesFallback();
    if (activateDestination || destination.m_active == nullptr || replaceFallback) {
      if (destination.m_active != nullptr) {
        if (!replaceFallback) {
          destination.m_previous = destination.m_active;
        }
        destination.m_active->setActive(false);
      }
      destination.m_active = workspace;
      workspace->setActive(true);
    }
    refreshWorkspaceMetadata();
    destination.refreshWorkspaceMetadata();
    reconcileDynamic();
    destination.reconcileDynamic();
    for (WorkspaceGroup* group : {this, &destination}) {
      group->m_output->updateVrr();
      group->m_output->updateHdr();
      wlr_output_schedule_frame(group->m_output->wlr());
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
      overview->onWorkspaceInventoryChanged(&destination);
      for (View* view : workspace->allViews()) {
        overview->onViewWorkspaceChanged(view);
      }
    }
    m_server->cursor()->clearConstraint();
    m_server->scheduleDisplacedViewRestore();
    return true;
  }

  Workspace* WorkspaceGroup::restoreTransferredWorkspace(const DisplacedWorkspace& origin) {
    if (!origin.transferredLayout || m_output == nullptr || m_output->wlr() == nullptr) {
      return nullptr;
    }
    Workspace* existing =
        origin.workspaceNamed ? workspaceNamed(origin.workspaceName) : workspaceAt(origin.workspaceIndex);
    if (existing != nullptr
        && !existing->displacedWorkspace()
        && (origin.workspaceNamed || (existing->transferred() && !existing->named()))) {
      return existing;
    }
    if (storedWorkspaceCount() >= kMaxWorkspaces) {
      return nullptr;
    }
    slideFinish();
    const size_t index = std::min(origin.workspaceIndex, m_workspaces.size());
    auto workspace = createConfiguredWorkspace(
        {origin.workspaceNamed ? origin.workspaceName : std::to_string(index + 1), origin.workspaceNamed,
         displacedWorkspaceLayout(origin)},
        index
    );
    workspace->m_transferred = true;
    if (displacedLayoutCurrent(origin)) {
      workspace->m_layoutModeOverride = origin.layoutModeOverride;
    }
    Workspace* result = workspace.get();
    m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index), std::move(workspace));
    refreshWorkspaceMetadata();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
    }
    return result;
  }

  Workspace* WorkspaceGroup::displacedDestination(std::shared_ptr<const DisplacedWorkspace> origin) {
    if (origin == nullptr || m_output == nullptr || m_output->wlr() == nullptr) {
      return nullptr;
    }
    const auto existing = std::ranges::find_if(m_workspaces, [&origin](const auto& workspace) {
      const auto& saved = workspace->displacedWorkspace();
      return saved != nullptr
          && saved->outputName == origin->outputName
          && saved->workspaceName == origin->workspaceName
          && saved->workspaceIndex == origin->workspaceIndex
          && saved->workspaceNamed == origin->workspaceNamed;
    });
    if (existing != m_workspaces.end()) {
      return existing->get();
    }
    if (storedWorkspaceCount() >= kMaxWorkspaces) {
      return nullptr;
    }
    const size_t index = m_workspaces.size();
    auto workspace = createConfiguredWorkspace(
        {origin->workspaceNamed ? origin->workspaceName : std::to_string(index + 1), origin->workspaceNamed,
         displacedWorkspaceLayout(*origin)},
        index
    );
    workspace->m_displacedWorkspace = std::move(origin);
    if (displacedLayoutCurrent(*workspace->m_displacedWorkspace)) {
      workspace->m_layoutModeOverride = workspace->m_displacedWorkspace->layoutModeOverride;
    }
    Workspace* result = workspace.get();
    m_workspaces.push_back(std::move(workspace));
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
    }
    return result;
  }

} // namespace umbriel
