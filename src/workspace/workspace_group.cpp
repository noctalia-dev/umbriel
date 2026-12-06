#include "config/config.h"
#include "config/resolve.h"
#include "config/store.h"
#include "core/log.h"
#include "input/cursor.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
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
      const OutputIdentity identity = workspace.group()->output()->identity();
      return workspace.named() ? resolveWorkspaceLayout(config(), identity, workspace.name(), index)
                               : resolveUnnamedWorkspaceLayout(config(), identity, index);
    }
  } // namespace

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
    m_omittedConfiguredNames = resolved.omittedNamed;
    if (m_omittedConfiguredNames > 0) {
      kLog.error(
          "{} named workspace declarations matching {} exceed the output limit and were omitted",
          m_omittedConfiguredNames, identity.connector.empty() ? "output" : identity.connector
      );
    }
    const size_t count = resolved.workspaces.size();
    m_workspaces.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      m_workspaces.push_back(createConfiguredWorkspace(std::move(resolved.workspaces[i]), i));
    }

    activate(m_workspaces.front().get());
    kLog.info(
        "workspace group for {} with {} workspaces", identity.connector.empty() ? "output" : identity.connector, count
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
  std::string WorkspaceGroup::nextWorkspaceId() {
    const std::string_view connector = m_output->identity().connector;
    for (;;) {
      std::string id = std::format("{}:{}", connector.empty() ? "output" : connector, m_nextHandleSerial++);
      const bool exists = std::ranges::any_of(m_server->outputs(), [&id](const auto& output) {
        const WorkspaceGroup* group = output->workspaceGroup();
        const auto matches = [&id](const auto& workspace) { return workspace->id() == id; };
        return group != nullptr
            && (std::ranges::any_of(group->m_workspaces, matches)
                || std::ranges::any_of(group->m_reservedWorkspaces, matches));
      });
      if (!exists) {
        return id;
      }
    }
  }

  std::unique_ptr<Workspace> WorkspaceGroup::createConfiguredWorkspace(ResolvedWorkspace workspace, size_t index) {
    wlr_ext_workspace_manager_v1* manager = m_server->workspaceManager();
    std::string id = nextWorkspaceId();
    wlr_ext_workspace_handle_v1* handle = wlr_ext_workspace_handle_v1_create(manager, id.c_str(), kWorkspaceCaps);
    // Group construction and the dynamic append/prepend/insert paths all funnel through here, and the payload is read
    // at idle time, after the caller has pushed the workspace into the list.
    m_server->scheduleIpcWorkspacesEvent();
    return std::make_unique<Workspace>(
        *this, handle, std::move(id), std::move(workspace.name), index, workspace.named, std::move(workspace.layout)
    );
  }

  Workspace* WorkspaceGroup::appendDynamicWorkspace() {
    const size_t index = m_workspaces.size();
    std::string name = std::to_string(index + 1);
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, index);
    auto workspace = createConfiguredWorkspace({std::move(name), false, std::move(layout)}, index);
    Workspace* result = workspace.get();
    m_workspaces.push_back(std::move(workspace));
    return result;
  }

  Workspace* WorkspaceGroup::prependDynamicWorkspace() {
    const std::string name = "1";
    const OutputIdentity identity = m_output->identity();
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), identity, 0);
    auto workspace = createConfiguredWorkspace({name, false, std::move(layout)}, 0);
    Workspace* result = workspace.get();
    m_workspaces.insert(m_workspaces.begin(), std::move(workspace));
    return result;
  }

  void WorkspaceGroup::refreshWorkspaceMetadata() {
    for (size_t index = 0; index < m_workspaces.size(); ++index) {
      Workspace* workspace = m_workspaces[index].get();
      const bool named = workspace->named();
      const std::string name = named ? workspace->name() : std::to_string(index + 1);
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
    for (const size_t slot : {index, static_cast<size_t>(target)}) {
      Workspace* moved = m_workspaces[slot].get();
      const bool named = moved->named();
      const std::string name = named ? moved->name() : std::to_string(slot + 1);
      ResolvedLayoutConfig layout = workspaceLayout(*moved, slot);
      if (const std::optional<LayoutMode> overrideMode = moved->layoutModeOverride()) {
        layout.mode = *overrideMode;
      }
      if (moved->layoutConfig() != layout) {
        moved->applyLayoutConfig(std::move(layout));
      }
      moved->rename(name, slot, named);
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onWorkspaceInventoryChanged(this);
    }
    return true;
  }

  void WorkspaceGroup::reconcileDynamicNames(const std::vector<ResolvedWorkspace>& resolved) {
    std::vector<std::string> desired;
    desired.reserve(resolved.size());
    for (const ResolvedWorkspace& workspace : resolved) {
      if (workspace.named && std::ranges::find(m_transferredNames, workspace.name) == m_transferredNames.end()) {
        desired.push_back(workspace.name);
      }
    }

    std::vector<std::string> claimed;
    claimed.reserve(desired.size());
    for (const auto& workspace : m_workspaces) {
      if (workspace->displacedWorkspace() || !workspace->named()) {
        continue;
      }
      if (workspace->transferred()) {
        claimed.push_back(workspace->name());
        continue;
      }
      const bool wanted = std::ranges::find(desired, workspace->name()) != desired.end();
      const bool duplicate = std::ranges::find(claimed, workspace->name()) != claimed.end();
      if (wanted && !duplicate) {
        claimed.push_back(workspace->name());
        continue;
      }
      workspace->rename(std::to_string(workspace->index() + 1), workspace->index(), false);
    }

    // Declarations added during a live reload enter at the top of
    // the dynamic list. Preserve declaration order among names added together,
    // and keep the optional leading unnamed sentinel first.
    for (const std::string& entry : std::views::reverse(desired)) {
      if (std::ranges::find(claimed, entry) != claimed.end()) {
        continue;
      }

      if (storedWorkspaceCount() >= kMaxWorkspaces) {
        Workspace* leadingSentinel = nullptr;
        if (config().workspaces.emptyAbove
            && !m_workspaces.empty()
            && !m_workspaces.front()->named()
            && !m_workspaces.front()->occupied()) {
          leadingSentinel = m_workspaces.front().get();
        }
        Workspace* trailingSentinel = nullptr;
        if (!m_workspaces.empty() && !m_workspaces.back()->named() && !m_workspaces.back()->occupied()) {
          trailingSentinel = m_workspaces.back().get();
        }
        auto reusable = std::ranges::find_if(m_workspaces, [&](const auto& workspace) {
          return workspace.get() != leadingSentinel
              && workspace.get() != trailingSentinel
              && !workspace->displacedWorkspace()
              && !workspace->named()
              && !workspace->occupied()
              && !workspace->launchReserved();
        });
        if (reusable == m_workspaces.end()) {
          // The declaration remains pending until an ordinary anonymous
          // workspace becomes empty. Sentinels are never repurposed as names.
          continue;
        }
        Workspace* workspace = reusable->get();
        ResolvedLayoutConfig layout = resolveWorkspaceLayout(config(), m_output->identity(), entry, workspace->index());
        workspace->rename(entry, workspace->index(), true);
        workspace->applyLayoutConfig(std::move(layout));
        claimed.push_back(entry);
        continue;
      }

      size_t index = 0;
      if (config().workspaces.emptyAbove
          && !m_workspaces.empty()
          && !m_workspaces.front()->named()
          && !m_workspaces.front()->occupied()) {
        index = 1;
      }
      ResolvedLayoutConfig layout = resolveWorkspaceLayout(config(), m_output->identity(), entry, index);
      auto workspace = createConfiguredWorkspace({entry, true, std::move(layout)}, index);
      m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index), std::move(workspace));
      claimed.push_back(entry);
    }
  }

  void WorkspaceGroup::reconcileInventory() {
    slideFinish();
    while (!m_reservedWorkspaces.empty()) {
      restoreLaunchWorkspace(*m_reservedWorkspaces.back());
    }
    m_transferredNames.clear();
    for (const auto& workspace : m_workspaces) {
      workspace->m_transferred = false;
    }
    const OutputIdentity identity = m_output->identity();
    auto resolvedSet = resolveWorkspacesForOutput(config(), identity);
    m_dynamic = resolvedSet.dynamic;

    if (m_dynamic) {
      reconcileDynamic();
      kLog.info(
          "reconciled {} to {} workspaces (0 windows relocated)",
          identity.connector.empty() ? "output" : identity.connector, m_workspaces.size()
      );
      return;
    }
    m_omittedConfiguredNames = 0;

    auto& resolved = resolvedSet.workspaces;
    auto old = std::move(m_workspaces);
    std::vector<std::unique_ptr<Workspace>> temporary;
    for (auto& workspace : old) {
      if (workspace->displacedWorkspace()) {
        temporary.push_back(std::move(workspace));
      }
    }
    std::erase_if(old, [](const auto& workspace) { return workspace == nullptr; });
    std::vector<std::unique_ptr<Workspace>> next(resolved.size());

    // Preserve workspace identity by name before using position as a fallback.
    for (size_t i = 0; i < resolved.size(); ++i) {
      const auto match = std::ranges::find_if(old, [&](const auto& workspace) {
        return resolved[i].named && workspace != nullptr && workspace->named() && workspace->name() == resolved[i].name;
      });
      if (match != old.end()) {
        next[i] = std::move(*match);
      }
    }

    for (size_t i = 0; i < resolved.size(); ++i) {
      if (next[i] == nullptr && i < old.size() && old[i] != nullptr) {
        next[i] = std::move(old[i]);
      }
      if (next[i] != nullptr) {
        next[i]->rename(resolved[i].name, i, resolved[i].named);
      } else {
        next[i] = createConfiguredWorkspace(std::move(resolved[i]), i);
      }
    }

    size_t excessTemporary = 0;
    for (auto& workspace : temporary) {
      if ((workspace->hasViews() || workspace->launchReserved()) && next.size() < kMaxWorkspaces) {
        const size_t index = next.size();
        const auto& origin = workspace->displacedWorkspace();
        workspace->rename(
            origin->workspaceNamed ? origin->workspaceName : std::to_string(index + 1), index, origin->workspaceNamed
        );
        next.push_back(std::move(workspace));
      } else {
        excessTemporary += workspace->hasViews() ? 1 : 0;
        old.push_back(std::move(workspace));
      }
    }
    if (excessTemporary > 0) {
      kLog.warn(
          "{} temporary workspaces no longer fit on {}; their windows retain their disconnected homes", excessTemporary,
          identity.connector.empty() ? "output" : identity.connector
      );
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
    for (const auto& removed : old) {
      if (removed == nullptr) {
        continue;
      }
      Workspace* fallback = m_workspaces[std::min(removed->index(), resolved.size() - 1)].get();
      if (removed.get() == m_active) {
        removed->setActive(false);
        replacementActive = fallback;
      }
      // setWorkspace() erases from the source workspace's view list, so relocate from a snapshot: allViews() hands
      // back the live vector and iterating it here would invalidate the iterator on the first move.
      const std::vector<View*> relocating = removed->allViews();
      for (View* view : relocating) {
        view->setWorkspace(fallback);
        ++relocatedViews;
      }
    }

    if (!previousSurvives) {
      m_previous = nullptr;
    }
    if (!activeSurvives) {
      m_active = replacementActive;
      m_active->setActive(true);
    }
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
    old.clear();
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

  void WorkspaceGroup::reconcileDynamic() {
    if (slideActive()) {
      return;
    }

    std::erase_if(m_reservedWorkspaces, [](const auto& workspace) { return !workspace->launchReserved(); });
    const bool removedTemporary = pruneDisplacedWorkspaces();
    const auto finishInventoryChange = [this] {
      refreshWorkspaceMetadata();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onWorkspaceInventoryChanged(this);
      }
    };
    if (!m_dynamic) {
      if (removedTemporary) {
        finishInventoryChange();
      }
      return;
    }

    const OutputIdentity identity = m_output->identity();
    ResolvedWorkspaceSet resolved = resolveWorkspacesForOutput(config(), identity);
    // Config is committed before reload side effects run. Overview teardown can therefore reach this method while
    // m_dynamic still reflects the old inventory type; leave the transition to reconcileInventory().
    if (!resolved.dynamic) {
      if (removedTemporary) {
        finishInventoryChange();
      }
      return;
    }
    if (resolved.omittedNamed != m_omittedConfiguredNames) {
      if (resolved.omittedNamed > 0) {
        kLog.error(
            "{} named workspace declarations matching {} exceed the output limit and were omitted",
            resolved.omittedNamed, identity.connector.empty() ? "output" : identity.connector
        );
      } else if (m_omittedConfiguredNames > 0) {
        kLog.info(
            "all named workspace declarations now fit on {}", identity.connector.empty() ? "output" : identity.connector
        );
      }
      m_omittedConfiguredNames = resolved.omittedNamed;
    }
    reconcileDynamicNames(resolved.workspaces);

    // Dynamic groups keep their active empty workspace until the user leaves it. It can serve as the trailing sentinel
    // when every workspace after it is another anonymous empty, but not when a named or occupied workspace follows it.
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

  void WorkspaceGroup::slideFinish() {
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

  bool WorkspaceGroup::slideBegin(bool includePrev, bool includeNext) {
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
    // A settle still running between neighbours is heading for a whole step, so where it is on screen minus that step
    // is where it sits relative to the workspace that is now active. A gesture that starts now carries on from there
    // rather than snapping the slide to the end of the animation first. A jump across several workspaces has a
    // non-neighbour on screen that the gesture cannot show, so that one snaps.
    const bool carry = m_slide.base != nullptr
        && std::max(m_slide.base->index(), m_active->index()) - std::min(m_slide.base->index(), m_active->index()) <= 1;
    const double start = carry ? m_slideAnim.current() - m_slideAnim.target() : 0.0;
    slideFinish();
    m_slide.base = m_active;
    beginReveal();
    m_slide.extent = extent;
    m_slide.progress = start;
    const size_t idx = m_active->index();
    m_slide.previous = (includePrev && idx > 0) ? workspaceAt(idx - 1) : nullptr;
    m_slide.next = includeNext ? workspaceAt(idx + 1) : nullptr;
    // A gesture moves these trees while the outgoing workspace is still active (it
    // deactivates at commit); beginSwitchTransition() lands any parked wait first.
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
      // One step is `extent` pixels, so a spring that can no longer move a pixel has already landed there: end it
      // now rather than letting it creep at amplitudes the pixel grid rounds away.
      static_cast<void>(m_slideAnim.finishSpringTail(m_slide.extent));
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
    // The trees travel before the outgoing workspace deactivates; the transition
    // these two enter lands the waits first.
    m_slide.base->beginSwitchTransition();
    workspace->beginSwitchTransition();
    slideApply(0.0);
    slideSettle(sign);
  }

  void WorkspaceGroup::select(Workspace* workspace) {
    if (workspace == nullptr || workspace->group() != this) {
      return;
    }
    Workspace* selected = workspace;
    if (m_active == workspace && config().workspaces.backAndForth && m_previous != nullptr && m_previous != m_active) {
      selected = m_previous;
    }
    // A scratchpad covers the workspace it was shown over, so switching away from it closes it unless it is sticky.
    if (ScratchpadManager* scratchpads = m_server->scratchpadManager();
        scratchpads != nullptr && selected != m_active && !scratchpads->stickyOn(m_output)) {
      scratchpads->dismissOn(m_output);
    }
    activate(selected);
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

  Workspace* WorkspaceGroup::createWorkspace(const char* /*name*/) {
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

  bool WorkspaceGroup::transferTo(Workspace& source, WorkspaceGroup& destination, std::string* error) {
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
    if (workspace->named() && std::ranges::any_of(destination.m_workspaces, [workspace](const auto& candidate) {
          return candidate->named() && candidate->name() == workspace->name();
        })) {
      return reject("output already has a workspace with that name");
    }

    // Both groups' slides end here, and the deactivation below lands the moving
    // workspace's parked waits before its tree is reparented.
    slideFinish();
    destination.slideFinish();
    const size_t sourceIndex = workspace->index();
    const size_t destinationIndex = destination.m_active != nullptr ? destination.m_active->index() + 1 : 0;
    if (workspace->named()) {
      if (std::ranges::find(m_transferredNames, workspace->name()) == m_transferredNames.end()) {
        m_transferredNames.push_back(workspace->name());
      }
      std::erase(destination.m_transferredNames, workspace->name());
    }
    workspace->setActive(false);
    auto moving = std::move(m_workspaces[sourceIndex]);
    m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(sourceIndex));
    // Every output retains a workspace, including a fixed inventory whose last member leaves.
    if (m_workspaces.empty()) {
      appendDynamicWorkspace();
    }
    if (m_active == workspace) {
      m_active = m_workspaces[sourceIndex > 0 ? sourceIndex - 1 : 0].get();
    }
    if (m_previous == workspace || m_previous == m_active) {
      m_previous = nullptr;
    }
    m_active->setActive(true);
    // The moving workspace has already left the inventory, so activation did not see its pinned windows.
    m_active->adoptPinnedViews(*workspace);

    workspace->transferTo(destination);
    destination.m_workspaces.insert(
        destination.m_workspaces.begin() + static_cast<std::ptrdiff_t>(destinationIndex), std::move(moving)
    );
    if (destination.m_active != nullptr) {
      destination.m_previous = destination.m_active;
      destination.m_active->setActive(false);
    }
    destination.m_active = workspace;
    workspace->setActive(true);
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
