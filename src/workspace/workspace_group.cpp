#include "workspace/workspace_group.h"

#include "config/config.h"
#include "config/resolve_layout.h"
#include "config/resolve_outputs.h"
#include "config/resolve_workspaces.h"
#include "config/store.h"
#include "core/animation_clock.h"
#include "core/log.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_context.h"
#include "workspace/workspace_inventory.h"
#include "workspace/workspace_layouts.h"
#include "workspace/workspace_order.h"
#include "workspace/workspace_protocol.h"
// clang-format off
#include <algorithm>
#include <cassert>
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

namespace umbriel {

  namespace {
    constexpr Logger kLog("workspace");
  } // namespace

  WorkspaceGroup::WorkspaceGroup(
      const WorkspaceContext& context, const WorkspaceProtocol& protocol, DesktopOutput& output
  )
      : m_context(context), m_output(&output), m_handle(protocol.manager(), *this),
        m_slide(*this, context.scene.outputs, context.scene.effects, context.desktop.scratchpads) {
    m_context.scene.clock.add(this);
    m_handle.enter(m_output->wlr());

    const OutputIdentity identity = m_output->identity();
    m_workspaceAxis = resolveWorkspaceAxis(config(), identity);
    auto resolved = resolveWorkspacesForOutput(config(), identity);
    m_dynamic = resolved.dynamic;
    m_global = resolved.global;
    const size_t count = resolved.workspaces.size();
    m_workspaces.reserve(std::max<size_t>(count, 1));
    for (size_t i = 0; i < count; ++i) {
      const bool persistent = !m_dynamic;
      m_workspaces.push_back(createConfiguredWorkspace(
          std::move(resolved.workspaces[i]), i, {.persistent = persistent, .homeOutput = {}, .order = {}}
      ));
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
    m_context.scene.clock.remove(this);
    m_slide.finish();
    m_active = nullptr;
    m_previous = nullptr;
    if (m_output->wlr() != nullptr) {
      m_handle.leave(m_output->wlr());
    }
    m_workspaces.clear();
    m_reservedWorkspaces.clear();
    m_context.session.events.changed(StateEvent::Workspaces);
  }

  std::unique_ptr<Workspace> WorkspaceGroup::createConfiguredWorkspace(
      ResolvedWorkspace workspace, size_t index, WorkspaceDeclaration declaration
  ) {
    // Group construction and the dynamic append/prepend/insert paths all funnel through here, and the payload is read
    // at idle time, after the caller has pushed the workspace into the list.
    m_context.session.events.changed(StateEvent::Workspaces);
    return std::make_unique<Workspace>(
        m_context, m_context.desktop.workspaces.newHandle(), std::move(workspace), std::move(declaration), this, index
    );
  }

  Workspace* WorkspaceGroup::insert(size_t index, std::unique_ptr<Workspace> workspace) {
    return m_workspaces.insert(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index), std::move(workspace))->get();
  }

  Workspace* WorkspaceGroup::insertAnonymous(size_t index) {
    ResolvedLayoutConfig layout = resolveUnnamedWorkspaceLayout(config(), m_output->identity(), index);
    return insert(index, createConfiguredWorkspace({std::to_string(index + 1), false, std::move(layout)}, index));
  }

  Workspace* WorkspaceGroup::appendFallbackWorkspace() {
    if (!m_global) {
      return insertAnonymous(m_workspaces.size());
    }
    const int number = m_context.desktop.workspaces.lowestFreeNumber();
    std::string name = std::to_string(number);
    const size_t index = m_workspaces.size();
    ResolvedLayoutConfig layout = resolveWorkspaceLayout(config(), m_output->identity(), name, index);
    return insert(
        index,
        createConfiguredWorkspace(
            {std::move(name), true, std::move(layout)}, index,
            {.origin = WorkspaceOrigin::Fallback, .homeOutput = {}, .order = number}
        )
    );
  }

  bool WorkspaceGroup::replacesFallback() const {
    return m_global
        && m_active != nullptr
        && m_active->origin() == WorkspaceOrigin::Fallback
        && !m_active->occupancy().occupied();
  }

  void WorkspaceGroup::claimGlobalName(Workspace& workspace) {
    if (!m_global || workspace.named()) {
      return;
    }
    // An empty workspace becomes a fallback; one holding windows becomes a runtime workspace.
    const int number = m_context.desktop.workspaces.lowestFreeNumber();
    workspace.rename(std::to_string(number), workspace.index(), true);
    workspace.updateDeclaration(
        {.origin = workspace.occupancy().occupied() ? WorkspaceOrigin::RuntimeNamed : WorkspaceOrigin::Fallback,
         .homeOutput = {},
         .order = number}
    );
  }

  void WorkspaceGroup::refreshWorkspaceMetadata() {
    // Every workspace on a global output carries a global name; this names any left over after a reload switches modes.
    for (const auto& workspace : m_workspaces) {
      claimGlobalName(*workspace);
    }
    std::vector<std::string> labels = workspaceLabels(m_workspaces);
    for (size_t index = 0; index < m_workspaces.size(); ++index) {
      Workspace* workspace = m_workspaces[index].get();
      ResolvedLayoutConfig layout =
          configuredWorkspaceLayout(m_context.desktop.workspaces, *workspace, index, TransferredLayout::Keep);
      // Keep a runtime layout switch across structural changes to a dynamic
      // group, while allowing numeric workspace rules to follow the new index.
      if (const std::optional<LayoutMode> overrideMode = workspace->layoutModeOverride()) {
        layout.mode = *overrideMode;
      }
      if (workspace->layoutConfig() != layout) {
        workspace->applyLayoutConfig(std::move(layout));
      }
      if (workspace->name() != labels[index] || workspace->index() != index) {
        workspace->rename(std::move(labels[index]), index, workspace->named());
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
    Workspace* result = insertAnonymous(std::min(index, m_workspaces.size()));
    refreshWorkspaceMetadata();
    inventoryChanged();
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
            && !m_workspaces[static_cast<size_t>(target)]->occupancy().occupied();
        if (targetIsTrailingEmpty) {
          return false;
        }
      } else if (config().workspaces.emptyAbove) {
        const bool targetIsLeadingEmpty =
            target == 0 && !m_workspaces[0]->named() && !m_workspaces[0]->occupancy().occupied();
        if (targetIsLeadingEmpty) {
          return false;
        }
      }
    }
    m_slide.finish();
    std::swap(m_workspaces[index], m_workspaces[static_cast<size_t>(target)]);
    if (m_dynamic) {
      reconcileDynamic();
      return true;
    }
    refreshWorkspaceMetadata();
    inventoryChanged();
    return true;
  }

  void WorkspaceGroup::reconcileInventory() {
    m_slide.finish();
    while (!m_reservedWorkspaces.empty()) {
      restoreLaunchWorkspace(*m_reservedWorkspaces.back());
    }
    for (const auto& workspace : m_workspaces) {
      workspace->setTransferred(false);
    }
    const OutputIdentity identity = m_output->identity();
    auto resolvedSet = resolveWorkspacesForOutput(config(), identity);
    m_dynamic = resolvedSet.dynamic;
    m_global = resolvedSet.global;

    if (m_dynamic) {
      for (const auto& workspace : m_workspaces) {
        if (!workspace->named()) {
          workspace->setPersistent(false);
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
      ensureActive();
      refreshWorkspaceMetadata();
      inventoryChanged();
      return;
    }

    // Fixed anonymous count (`workspaces = N`): keep all live named workspaces and displaced refuges, and adjust
    // the anonymous workspace count to match `resolvedSet.workspaces.size()`.
    const size_t target = resolvedSet.workspaces.size();
    const auto kept = std::ranges::stable_partition(m_workspaces, [](const auto& workspace) {
      return !workspace->named() && !workspace->home().origin();
    });
    auto anonymous = static_cast<size_t>(kept.begin() - m_workspaces.begin());
    for (size_t index = 0; index < std::min(anonymous, target); ++index) {
      m_workspaces[index]->setPersistent(true);
    }
    for (; anonymous < target && m_workspaces.size() < kMaxWorkspaces; ++anonymous) {
      insert(
          anonymous,
          createConfiguredWorkspace(
              std::move(resolvedSet.workspaces[anonymous]), anonymous,
              {.persistent = true, .homeOutput = {}, .order = {}}
          )
      );
    }
    std::vector<std::unique_ptr<Workspace>> removed;
    while (anonymous > target) {
      removed.push_back(take(target));
      --anonymous;
    }

    const Workspace* const shown = m_active;
    Workspace* replacement = nullptr;
    size_t relocatedViews = 0;
    for (const auto& workspace : removed) {
      Workspace* fallback = m_workspaces[std::min(workspace->index(), m_workspaces.size() - 1)].get();
      if (workspace.get() == m_active) {
        workspace->setActive(false);
        replacement = fallback;
      }
      const std::vector<View*> relocating = workspace->allViews();
      for (View* view : relocating) {
        view->setWorkspace(fallback);
        ++relocatedViews;
      }
    }
    if (replacement != nullptr) {
      m_active = replacement;
      m_active->setActive(true);
    }
    ensureActive();
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
    removed.clear();
    refreshWorkspaceMetadata();
    inventoryChanged();
    if (relocatedViews > 0 || m_active != shown) {
      m_context.pointer.releaseConstraint();
      m_context.focus.refocus();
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
    m_slide.finish();
    m_workspaceAxis = axis;
  }

  void WorkspaceGroup::refreshLayouts() {
    refreshWorkspaceAxis();
    for (const auto& workspace : m_workspaces) {
      // A config reload reasserts the configured mode, dropping any runtime
      // workspace-set-layout override.
      workspace->clearLayoutModeOverride();
      ResolvedLayoutConfig layout = configuredWorkspaceLayout(
          m_context.desktop.workspaces, *workspace, workspace->index(), TransferredLayout::Resolve
      );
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
    std::ranges::copy_if(
        m_context.desktop.scratchpads.pads().workspaces(), std::back_inserter(pads),
        [this](const Workspace* pad) { return pad->group() == this; }
    );
    return pads;
  }

  std::unique_ptr<Workspace> WorkspaceGroup::take(size_t index) {
    std::unique_ptr<Workspace> workspace = std::move(m_workspaces[index]);
    m_workspaces.erase(m_workspaces.begin() + static_cast<std::ptrdiff_t>(index));
    if (m_previous == workspace.get()) {
      m_previous = nullptr;
    }
    m_context.session.events.changed(StateEvent::Workspaces);
    return workspace;
  }

  void WorkspaceGroup::inventoryChanged() {
    if (m_context.overviewActive()) {
      m_context.desktop.overview.onWorkspaceInventoryChanged(this);
    }
  }

  void WorkspaceGroup::ensureActive() {
    if (m_active == nullptr && !m_workspaces.empty()) {
      m_active = m_workspaces.front().get();
      m_active->setActive(true);
    }
  }

  bool WorkspaceGroup::pruneDisplacedWorkspaces() {
    bool removed = false;
    for (size_t index = m_workspaces.size(); index-- > 0;) {
      Workspace* workspace = m_workspaces[index].get();
      if (!workspace->home().origin() || workspace->hasViews() || workspace->launchReserved()) {
        continue;
      }
      if (m_active == workspace) {
        auto replacement =
            std::ranges::find_if(m_workspaces, [](const auto& candidate) { return !candidate->home().origin(); });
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
      take(index);
      removed = true;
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
          || workspace->home().origin()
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
      take(index);
      removed = true;
    }
    return removed;
  }

  void WorkspaceGroup::reconcileDynamic(Workspace* protect) {
    if (m_slide.active()) {
      return;
    }

    std::erase_if(m_reservedWorkspaces, [](const auto& workspace) { return !workspace->launchReserved(); });
    const bool removedTemporary = pruneDisplacedWorkspaces();
    const bool removedEphemeral = pruneEphemeralWorkspaces(protect);
    const auto finishInventoryChange = [this] {
      refreshWorkspaceMetadata();
      inventoryChanged();
    };
    if (!m_dynamic) {
      // Every output keeps a workspace: pruning the last refuge or ephemeral workspace leaves the fallback behind.
      if (m_workspaces.empty()) {
        appendFallbackWorkspace();
      }
      ensureActive();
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
    const EmptyKeepers keepers = emptyKeepers(m_workspaces, m_active, emptyAbove);
    for (size_t index = m_workspaces.size(); index-- > 0;) {
      // min_workspaces is a floor on the count, not on a position. Pruning runs from the end, so it stops as soon as
      // the group would shrink past the floor and the surviving empties are the lowest-numbered ones.
      if (m_workspaces.size() <= minimum) {
        break;
      }
      Workspace* workspace = m_workspaces[index].get();
      if (!workspace->named()
          && !workspace->home().origin()
          && std::ranges::none_of(workspace->allViews(), &View::mapped)
          && !workspace->hasPendingLaunchView()
          && !keepers.keeps(workspace)) {
        std::unique_ptr<Workspace> removed = take(index);
        if (removed->launchReserved()) {
          removed->setListed(false);
          m_reservedWorkspaces.push_back(std::move(removed));
        }
      }
    }
    // Reuse retained entries before allocating more workspaces to meet the configured floor.
    while (m_workspaces.size() < minimum && !m_reservedWorkspaces.empty()) {
      restoreLaunchWorkspace(*m_reservedWorkspaces.back());
    }
    while (m_workspaces.size() < minimum) {
      insertAnonymous(m_workspaces.size());
    }
    if ((m_workspaces.empty() || !emptyAnonymous(*m_workspaces.back()) || m_workspaces.back().get() == keepers.front)
        && storedWorkspaceCount() < kMaxWorkspaces) {
      insertAnonymous(m_workspaces.size());
    }
    if (emptyAbove && keepers.front == nullptr && storedWorkspaceCount() < kMaxWorkspaces) {
      insertAnonymous(0);
    }

    ensureActive();
    finishInventoryChange();
    if (!m_context.desktop.workspaces.parked().empty()) {
      m_context.desktop.workspaces.reattachParked();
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
          && !ws->home().origin()
          && !ws->occupancy().occupied()
          && ws != m_active
          && !ws->launchReserved()
          && !ws->hasPendingLaunchView()) {
        take(i);
        refreshWorkspaceMetadata();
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
    insert(index, std::move(*entry));
    m_reservedWorkspaces.erase(entry);
    refreshWorkspaceMetadata();
    workspace.setListed(true);
    m_context.session.events.changed(StateEvent::Workspaces);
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
        if (!entry->home().origin()) {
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

  Workspace* WorkspaceGroup::nativeWorkspace() const {
    if (m_active != nullptr && !m_active->home().origin()) {
      return m_active;
    }
    const auto native =
        std::ranges::find_if(m_workspaces, [](const auto& workspace) { return !workspace->home().origin(); });
    return native != m_workspaces.end() ? native->get() : nullptr;
  }

  size_t WorkspaceGroup::positionOf(const Workspace& workspace) const {
    const auto entry = std::ranges::find(m_workspaces, &workspace, &std::unique_ptr<Workspace>::get);
    return static_cast<size_t>(entry - m_workspaces.begin());
  }

  bool WorkspaceGroup::lists(const Workspace& workspace) const { return positionOf(workspace) < m_workspaces.size(); }

  bool WorkspaceGroup::tickAnimations(double nowMsec) {
    bool active = m_slide.tick(nowMsec);
    // After the slide, whose end may have dropped an emptied workspace.
    for (const auto& workspace : m_workspaces) {
      active = workspace->reflow().tick(nowMsec) || active;
    }
    for (Workspace* pad : scratchpadWorkspaces()) {
      active = pad->reflow().tick(nowMsec) || active;
    }
    return active;
  }

  bool WorkspaceGroup::hasActiveAnimations() const {
    return m_slide.animating()
        || std::ranges::any_of(m_workspaces, [](const auto& workspace) { return workspace->reflow().active(); })
        || std::ranges::any_of(scratchpadWorkspaces(), [](const Workspace* pad) { return pad->reflow().active(); });
  }

  void WorkspaceGroup::activate(Workspace* workspace, bool animate) {
    if (workspace == nullptr || workspace->group() != this || workspace->scratchpad()) {
      return;
    }
    restoreLaunchWorkspace(*workspace);
    if (m_active == workspace) {
      return;
    }
    m_slide.finish();
    const bool overviewActive = m_context.overviewActive();
    // The real trees are hidden while overview runs: the filmstrip scroll is
    // the transition, so never start a slide underneath it.
    if (animate
        && config().animation.enabled
        && config().animation.workspaces.enabled
        && m_active != nullptr
        && !m_context.session.state.hidden()
        && !overviewActive
        && m_slide.switchTo(*workspace)) {
      return;
    }
    replaceActive(*workspace);
    kLog.debug("activate workspace {} on {}", m_active->name(), m_output->wlr()->name);
    if (overviewActive) {
      m_context.desktop.overview.onWorkspaceActivated(this);
    }
    reconcileDynamic();
  }

  void WorkspaceGroup::replaceActive(Workspace& workspace) {
    if (m_active != nullptr) {
      m_previous = m_active;
      m_active->setActive(false);
    }
    m_active = &workspace;
    m_active->setActive(true);
  }

  void WorkspaceGroup::showArrival(Workspace& workspace) {
    Workspace* previous = replacesFallback() ? m_previous : m_active;
    replaceActive(workspace);
    m_previous = previous;
  }

  void WorkspaceGroup::select(Workspace* workspace) {
    if (workspace == nullptr || workspace->group() != this) {
      return;
    }
    m_context.desktop.workspaces.syncFocused();
    Workspace* selected = workspace;
    // back_and_forth applies only to the workspace you are on: the active one on the pointer output. Selecting a
    // workspace another output already shows just brings focus there. The way back stays on this output: the
    // session-wide last workspace counts only when it is here, so it can never switch another output's workspace.
    if (m_active == workspace
        && config().workspaces.backAndForth
        && m_output != nullptr
        && m_output == m_context.scene.outputs.preferred()) {
      Workspace* last = m_context.desktop.workspaces.lastFocused();
      if (last != nullptr && last != workspace && last->group() == this) {
        selected = last;
      } else if (m_previous != nullptr && m_previous != m_active) {
        selected = m_previous;
      }
    }
    // A scratchpad covers the workspace it was shown over, so switching away from it closes it unless it is sticky.
    if (ScratchpadManager& scratchpads = m_context.desktop.scratchpads;
        selected != m_active && !scratchpads.pads().stickyOn(m_output)) {
      scratchpads.dismissOn(m_output);
    }
    activate(selected);
    m_context.desktop.workspaces.recordFocused(selected);
    m_context.pointer.releaseConstraint();
    m_context.focus.refocus(m_output);
    m_context.pointer.sceneChanged();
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
      m_context.pointer.releaseConstraint();
      m_context.focus.refocus(m_output);
      return;
    }
    m_active->setActive(false);
    m_active = nullptr;
    m_context.pointer.releaseConstraint();
    m_context.focus.refocus(m_output);
  }

  void WorkspaceGroup::beginBrowse() {
    m_browseStart = {
        .active = m_active != nullptr ? m_active->id() : std::string(),
        .previous = m_previous != nullptr ? m_previous->id() : std::string(),
    };
  }

  void WorkspaceGroup::endBrowse() {
    // An output connected while browsing has no start to return to.
    if (m_browseStart.active.empty()) {
      return;
    }
    const bool returned = m_active != nullptr && m_active->id() == m_browseStart.active;
    const std::string& previous = returned ? m_browseStart.previous : m_browseStart.active;
    const auto entry =
        std::ranges::find_if(m_workspaces, [&previous](const auto& workspace) { return workspace->id() == previous; });
    m_previous = entry != m_workspaces.end() ? entry->get() : nullptr;
  }

  Workspace* WorkspaceGroup::createWorkspace(const char* name) {
    if (name != nullptr && *name != '\0') {
      if (Workspace* existing = m_context.desktop.workspaces.findByName(name)) {
        return existing;
      }
      std::optional<int> order;
      if (const auto index = workspaceSelectorIndex(name)) {
        order = static_cast<int>(*index);
      }
      return createNamedWorkspace(name, {.origin = WorkspaceOrigin::RuntimeNamed, .homeOutput = {}, .order = order});
    }
    if (!m_dynamic) {
      return nullptr;
    }
    const auto empty = std::ranges::find_if(m_workspaces.rbegin(), m_workspaces.rend(), [](const auto& workspace) {
      return !workspace->home().origin() && !workspace->named() && !workspace->occupancy().occupied();
    });
    if (empty != m_workspaces.rend()) {
      kLog.debug("using empty dynamic workspace for create request on {}", m_output->wlr()->name);
      return empty->get();
    }
    return insertDynamicWorkspace(m_workspaces.size());
  }

  Workspace*
  WorkspaceGroup::createNamedWorkspace(std::string name, WorkspaceDeclaration declaration, std::string* error) {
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
    if (m_context.desktop.workspaces.findByName(name) != nullptr) {
      if (error != nullptr) {
        *error = "workspace already exists: " + name;
      }
      return nullptr;
    }
    ResolvedLayoutConfig layout = resolveWorkspaceLayout(
        config(), m_context.desktop.workspaces.layoutIdentity(declaration.homeOutput, m_output), name,
        m_workspaces.size()
    );
    auto workspace = createConfiguredWorkspace(
        {std::move(name), true, std::move(layout)}, m_workspaces.size(), std::move(declaration)
    );
    const size_t insertIndex = workspaceInsertIndex(m_workspaces, *workspace, m_dynamic, m_active);
    Workspace* result = insert(insertIndex, std::move(workspace));
    // The fallback is pruned once the new workspace takes its place.
    if (replacesFallback()) {
      showArrival(*result);
    }
    refreshWorkspaceMetadata();
    reconcileDynamic(result);
    inventoryChanged();
    return result;
  }

  Workspace* WorkspaceGroup::adoptWorkspace(std::unique_ptr<Workspace> workspace) {
    assert(workspace != nullptr && canAdopt());
    m_slide.finish();
    Workspace* result = workspace.get();
    claimGlobalName(*result);
    const size_t insertIndex = workspaceInsertIndex(m_workspaces, *result, m_dynamic, m_active);
    insert(insertIndex, std::move(workspace));
    result->attachToGroup(*this, insertIndex);
    if (m_active == nullptr || replacesFallback()) {
      showArrival(*result);
    }
    refreshWorkspaceMetadata();
    reconcileDynamic(result);
    m_output->presentationChanged();
    wlr_output_schedule_frame(m_output->wlr());
    if (m_context.overviewActive()) {
      m_context.desktop.overview.onWorkspaceInventoryChanged(this);
      for (View* view : result->allViews()) {
        m_context.desktop.overview.onViewWorkspaceChanged(view);
      }
    }
    return result;
  }

  std::unique_ptr<Workspace> WorkspaceGroup::detachWorkspace(Workspace& workspace) {
    if (!lists(workspace)) {
      return nullptr;
    }
    m_slide.finish();
    const size_t index = positionOf(workspace);
    auto detached = take(index);
    if (m_active == &workspace) {
      m_active = !m_workspaces.empty() ? m_workspaces[index > 0 ? index - 1 : 0].get() : nullptr;
      if (m_active != nullptr) {
        m_active->setActive(true);
        m_active->adoptPinnedViews(workspace);
      }
    }
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
    detached->detachFromGroup();
    refreshWorkspaceMetadata();
    return detached;
  }

  bool WorkspaceGroup::transferTo(
      Workspace& source, WorkspaceGroup& destination, WorkspaceTransfer transfer, std::string* error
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
    m_slide.finish();
    destination.m_slide.finish();
    if (!lists(source)) {
      return reject("no workspace to transfer");
    }
    const size_t sourceIndex = positionOf(source);
    destination.claimGlobalName(*workspace);
    const size_t destinationIndex =
        workspaceInsertIndex(destination.m_workspaces, *workspace, destination.m_dynamic, destination.m_active);
    workspace->setActive(false);
    // Every output retains a workspace, including a fixed or global inventory whose last member leaves. The fallback
    // is added while the leaving workspace still claims its name, so a global fallback never takes that number.
    if (m_workspaces.size() == 1) {
      appendFallbackWorkspace();
    }
    auto moving = take(sourceIndex);
    if (m_active == workspace) {
      // The source shows the workspace it showed before, else the leaving workspace's neighbour.
      m_active = m_previous != nullptr ? m_previous : m_workspaces[sourceIndex > 0 ? sourceIndex - 1 : 0].get();
    }
    if (m_previous == m_active) {
      m_previous = nullptr;
    }
    m_active->setActive(true);
    // The moving workspace has already left the inventory, so activation did not see its pinned windows.
    m_active->adoptPinnedViews(*workspace);

    if (transfer != WorkspaceTransfer::Evacuate) {
      workspace->home().clearDisplacedFrom();
    }
    destination.insert(destinationIndex, std::move(moving));
    workspace->transferTo(destination, destinationIndex);
    if (transfer == WorkspaceTransfer::Move || destination.m_active == nullptr || destination.replacesFallback()) {
      destination.showArrival(*workspace);
    }
    refreshWorkspaceMetadata();
    destination.refreshWorkspaceMetadata();
    reconcileDynamic();
    destination.reconcileDynamic();
    for (WorkspaceGroup* group : {this, &destination}) {
      group->m_output->presentationChanged();
      wlr_output_schedule_frame(group->m_output->wlr());
    }
    if (m_context.overviewActive()) {
      m_context.desktop.overview.onWorkspaceInventoryChanged(this);
      m_context.desktop.overview.onWorkspaceInventoryChanged(&destination);
      for (View* view : workspace->allViews()) {
        m_context.desktop.overview.onViewWorkspaceChanged(view);
      }
    }
    m_context.pointer.releaseConstraint();
    return true;
  }

  std::unique_ptr<Workspace> WorkspaceGroup::createFromOrigin(const DisplacedWorkspace& origin, size_t index) {
    auto workspace = createConfiguredWorkspace(
        {origin.workspaceNamed ? origin.workspaceName : std::to_string(index + 1), origin.workspaceNamed,
         displacedWorkspaceLayout(origin)},
        index
    );
    if (displacedLayoutCurrent(origin)) {
      workspace->restoreLayoutModeOverride(origin.layoutModeOverride);
    }
    return workspace;
  }

  Workspace* WorkspaceGroup::restoreTransferredWorkspace(const DisplacedWorkspace& origin) {
    if (!origin.transferredLayout || m_output == nullptr || m_output->wlr() == nullptr) {
      return nullptr;
    }
    Workspace* existing =
        origin.workspaceNamed ? workspaceNamed(origin.workspaceName) : workspaceAt(origin.workspaceIndex);
    if (existing != nullptr
        && !existing->home().origin()
        && (origin.workspaceNamed || (existing->transferred() && !existing->named()))) {
      return existing;
    }
    if (storedWorkspaceCount() >= kMaxWorkspaces) {
      return nullptr;
    }
    m_slide.finish();
    const size_t index = std::min(origin.workspaceIndex, m_workspaces.size());
    Workspace* result = insert(index, createFromOrigin(origin, index));
    result->setTransferred(true);
    refreshWorkspaceMetadata();
    inventoryChanged();
    return result;
  }

  Workspace* WorkspaceGroup::displacedDestination(std::shared_ptr<const DisplacedWorkspace> origin) {
    if (origin == nullptr || m_output == nullptr || m_output->wlr() == nullptr) {
      return nullptr;
    }
    const auto existing = std::ranges::find_if(m_workspaces, [&origin](const auto& workspace) {
      const auto& saved = workspace->home().origin();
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
    Workspace* result = insert(index, createFromOrigin(*origin, index));
    result->home().setOrigin(std::move(origin));
    inventoryChanged();
    return result;
  }

} // namespace umbriel
