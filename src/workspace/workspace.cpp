#include "workspace/workspace.h"

#include "config/config.h"
#include "config/resolve_workspaces.h"
#include "config/store.h"
#include "core/animation_clock.h"
#include "core/easing.h"
#include "core/log.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "layout/dwindle.h"
#include "layout/master.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/presentation_coords.h"
#include "scene/scene_roots.h"
#include "scene/ssd_frame_geometry.h"
#include "scene/update_batch.h"
#include "view/floating.h"
#include "view/pointer_hold.h"
#include "view/registry.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "workspace/displaced_workspace.h"
#include "workspace/scratchpad.h"
#include "workspace/view_constraints.h"
#include "workspace/workspace_context.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <limits>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>
#include "wlr.h"
// clang-format on

namespace umbriel {

  namespace {
    constexpr Logger kLog("workspace");
  } // namespace

  Workspace::Workspace(
      const WorkspaceContext& context, WorkspaceHandle handle, ResolvedWorkspace resolved,
      WorkspaceDeclaration declaration, WorkspaceGroup* group, size_t index
  )
      : m_context(context), m_group(group), m_handle(std::move(handle)), m_name(std::move(resolved.name)),
        m_index(index), m_named(resolved.named), m_declaration(std::move(declaration)),
        m_layout(createLayout(resolved.layout.mode)), m_layoutConfig(std::move(resolved.layout)),
        m_layoutMode(m_layoutConfig.mode),
        m_trees(
            group != nullptr ? group->output()->viewRoot() : context.scene.roots.tree(SceneRoot::Windows),
            group != nullptr ? group->output()->fullscreenRoot() : context.scene.roots.tree(SceneRoot::Fullscreen)
        ),
        m_projection(*this, context.scene.outputs, context.hold),
        m_snapshots(*this, m_trees, context.scene.closeSnapshots, context.scene.roots, context.desktop.scratchpads),
        m_reflow(*this, m_snapshots, context.hold, context.scene.clock), m_transition(*this, m_trees, context.hold),
        m_focusMemory(*this, context.desktop.views, context.focus) {
    m_launchAnchor->workspace = this;
    m_layout->setConfig(&m_layoutConfig);
    m_layout->setConstraints(&viewLayoutConstraints);
    m_handle.represent(*this);
    m_handle.setName(m_name);
    if (m_group != nullptr) {
      m_handle.setGroup(&m_group->handle());
      m_handle.setIndex(m_index);
    } else {
      m_handle.setGroup(nullptr);
      m_trees.setEnabled(false);
    }
  }

  Workspace::Workspace(
      const WorkspaceContext& context, WorkspaceGroup& group, std::string_view scratchpadName,
      ResolvedLayoutConfig layoutConfig
  )
      : Workspace(
            context, WorkspaceHandle(std::format("scratchpad:{}", scratchpadName)),
            ResolvedWorkspace{std::string(scratchpadName), true, std::move(layoutConfig)}, WorkspaceDeclaration{},
            &group
        ) {
    m_scratchpad = true;
    m_active = true;
    // Fullscreen windows stay with their pad, above its backdrop; ScratchpadManager::updateStacking() lifts the pad
    // over fullscreen windows for them.
    wlr_scene_tree* root = m_context.scene.roots.tree(SceneRoot::Scratchpads);
    m_trees.moveTo(root, root);
  }

  void Workspace::rejoin(View* view, bool ownsNamedScrollingColumnExtent) {
    view->setWorkspace(this, false);
    m_namedColumns.setOwnsExtent(view, ownsNamedScrollingColumnExtent);
  }

  Workspace::~Workspace() {
    m_context.desktop.workspaces.forget(this);
    m_context.pointer.workspaceGone(this);
    m_launchAnchor->workspace = nullptr;
    // Windows leaving with the workspace are no longer anyone's tabs.
    m_tabs.releaseAll();
    m_snapshots.discard();
    m_reflow.finish();
    for (View* view : m_views) {
      view->motion().cancel();
      const bool fs = view->role().currentFullscreen() || view->role().scheduledFullscreen();
      view->stacking().setParent(
          fs ? m_context.scene.roots.tree(SceneRoot::Fullscreen) : m_context.scene.roots.tree(SceneRoot::Windows)
      );
      view->detachWorkspace();
    }
    m_views.clear();
  }

  void Workspace::invalidateLaunchReservations() {
    m_launchAnchor->workspace = nullptr;
    m_launchAnchor = std::make_shared<WorkspaceLaunchAnchor>();
    m_launchAnchor->workspace = this;
  }

  void Workspace::rememberCaptureContext() {
    if (m_displacedFrom && m_captureOutput) {
      return;
    }
    if (m_group != nullptr) {
      const OutputIdentity identity = m_group->output()->identity();
      m_captureOutput = OwnedOutputIdentity{
          std::string(identity.connector), std::string(identity.make), std::string(identity.model),
          std::string(identity.serial)
      };
      m_captureIndex = m_index;
    }
  }

  void Workspace::detachFromGroup() {
    m_transition.end();
    m_reflow.finish();
    m_snapshots.discard();
    setActive(false);
    for (View* view : m_views) {
      view->motion().cancel();
      if (!m_scratchpad) {
        view->floatingGeometry().rememberPosition();
      }
    }
    m_group = nullptr;
    m_handle.setGroup(nullptr);
    m_handle.setActive(false);
    if (!m_scratchpad) {
      m_trees.setEnabled(false);
      m_trees.moveTo(m_context.scene.roots.tree(SceneRoot::Windows), m_context.scene.roots.tree(SceneRoot::Fullscreen));
    }
    for (View* view : m_views) {
      view->ruleEffects().refreshState();
    }
    m_context.session.events.changed(StateEvent::Windows);
    m_context.session.events.changed(StateEvent::Workspaces);
  }

  void Workspace::attachToGroup(WorkspaceGroup& group, size_t index) {
    joinGroup(group, index);
    if (!m_scratchpad) {
      // An attached workspace's trees stay enabled; per-view visibility follows the active workspace.
      m_trees.setEnabled(true);
      applyVisibility();
    }
    refreshGroupMembers();
  }

  void Workspace::joinGroup(WorkspaceGroup& group, size_t index) {
    m_group = &group;
    // DesktopOutput and position must change together before any view can re-resolve its rules, and the position is
    // the insertion one, never the old output's.
    rename(m_name, index, m_named);
    m_handle.setGroup(&group.handle());
    if (!m_displacedFrom) {
      m_captureOutput.reset();
    }
    if (!m_scratchpad) {
      m_trees.moveTo(group.output()->viewRoot(), group.output()->fullscreenRoot());
      for (View* view : m_views) {
        view->floatingGeometry().restorePosition();
      }
    }
  }

  void Workspace::refreshGroupMembers() {
    // Attached dialogs share their placement root's workspace without being layout members.
    for (const auto& view : m_context.desktop.views.all()) {
      if (view->workspace() != this) {
        continue;
      }
      view->notifyOutputScale();
      if (view->mapped()) {
        view->foreign().setOutput(m_group->output());
        // Also re-resolves `match.output` rules against the new output.
        view->ruleEffects().refreshState();
      }
    }
    m_context.session.events.changed(StateEvent::Windows);
    m_context.session.events.changed(StateEvent::Workspaces);
    markArrange(false);
  }

  bool Workspace::holdsFullscreenView(const View* ignored) const {
    return std::ranges::any_of(m_views, [ignored](const View* view) {
      return view != ignored
          && view->mapped()
          && (view->role().scheduledFullscreen() || view->role().currentFullscreen());
    });
  }

  bool Workspace::captureBlocked() const {
    if (m_scratchpad) {
      return false;
    }
    if (m_displacedWorkspace) {
      // A temporary refuge keeps the original workspace policy, just as it keeps the original layout.
      return m_displacedWorkspace->captureBlocked(config());
    }
    const bool useSavedContext = m_captureOutput && (m_group == nullptr || m_displacedFrom);
    std::optional<OutputIdentity> identity;
    if (useSavedContext) {
      identity = OutputIdentity{
          m_captureOutput->connector, m_captureOutput->make, m_captureOutput->model, m_captureOutput->serial
      };
    } else if (m_group != nullptr) {
      identity = m_group->output()->identity();
    }
    return resolveWorkspaceCaptureBlocked(
        config(), m_named ? std::optional<std::string_view>{m_name} : std::nullopt,
        useSavedContext ? m_captureIndex : m_index, identity ? &*identity : nullptr
    );
  }

  bool Workspace::onPoweredOutput() const { return output() != nullptr && output()->wlr()->enabled; }

  DesktopOutput* Workspace::output() const { return m_group != nullptr ? m_group->output() : nullptr; }

  bool Workspace::onShow() const { return m_active || m_transition.active() || m_context.overviewActive(); }

  bool Workspace::presents(const View& view) const {
    return view.onActiveWorkspace() || m_transition.active() || m_context.overviewActive();
  }

  void Workspace::setListed(bool listed) { m_handle.setGroup(listed ? &m_group->handle() : nullptr); }

  void Workspace::transferTo(WorkspaceGroup& group, size_t index) {
    // The waits are already landed: transferTo()'s caller deactivates this
    // workspace before it gets here, and deactivation flushes every member.
    m_transition.end();
    m_reflow.finish();
    m_snapshots.discard();
    for (View* view : m_views) {
      view->motion().cancel();
      // A scratchpad remaps its floats itself as it roams.
      if (!m_scratchpad) {
        view->floatingGeometry().rememberPosition();
      }
      view->clearDisplaced();
    }
    m_displacedWorkspace.reset();
    m_transferred = true;
    joinGroup(group, index);
    refreshGroupMembers();
  }

  ScrollingLayout* Workspace::scrollingLayout() {
    return m_layoutMode == LayoutMode::Scrolling ? static_cast<ScrollingLayout*>(m_layout.get()) : nullptr;
  }

  DwindleLayout* Workspace::dwindleLayout() {
    return m_layoutMode == LayoutMode::Dwindle ? static_cast<DwindleLayout*>(m_layout.get()) : nullptr;
  }

  MasterStackLayout* Workspace::masterLayout() {
    return m_layoutMode == LayoutMode::Master ? dynamic_cast<MasterStackLayout*>(m_layout.get()) : nullptr;
  }

  const ScrollingLayout* Workspace::scrollingLayout() const {
    return m_layoutMode == LayoutMode::Scrolling ? static_cast<const ScrollingLayout*>(m_layout.get()) : nullptr;
  }

  ScrollingLayout* Workspace::placedStrip() { return output() != nullptr ? scrollingLayout() : nullptr; }

  bool Workspace::scrollingVertical() const {
    return scrollingLayout() != nullptr && m_layoutConfig.scrolling.direction == ScrollingDirection::Vertical;
  }

  void Workspace::setActive(bool active) {
    if (m_active == active) {
      return;
    }
    m_active = active;
    m_handle.setActive(active);
    applyVisibility();
    m_snapshots.sync();
    if (active && m_group != nullptr) {
      // Pinned windows belong to their output, so they always follow its active workspace.
      for (size_t index = 0; index < m_group->workspaceCount(); ++index) {
        if (Workspace* sibling = m_group->workspaceAt(index); sibling != nullptr && sibling != this) {
          adoptPinnedViews(*sibling);
        }
      }
      markArrange(false);
      m_group->output()->presentationChanged();
      m_context.pointer.dropTargetsChanged();
    }
    m_context.session.events.changed(StateEvent::Workspaces);
  }

  void Workspace::updateUrgent() {
    const bool urgent = std::ranges::any_of(m_views, [](const View* view) { return view->activation().urgent(); });
    m_handle.setUrgent(urgent);
    m_context.session.events.changed(StateEvent::Workspaces);
  }

  void Workspace::setFocusedView(View* view, bool raise, bool settleLayers) {
    if (view != nullptr && view->workspace() != this) {
      return;
    }
    m_focusMemory.focusing(view, raise);
    if (m_focusedView != view) {
      View* previous = m_focusedView;
      m_focusedView = view;
      m_context.session.events.changed(StateEvent::Workspaces);
      if (previous != nullptr && previous->workspace() == this) {
        previous->stacking().syncTransientParent();
      }
    }
    m_floating.focusChanged(view, raise, settleLayers);
    // Whatever focused a tab, a click on its bar, a keybind, activation, or IPC, puts that tab on show.
    m_tabs.focusChanged(view);
    // Focusing a covered tile ends the maximize, so the focused tile is never hidden.
    if (view != nullptr && view->placement().tiled() && m_layout->columnOf(view) >= 0 && view != m_cover.tile()) {
      m_cover.end();
    }
  }

  void Workspace::addView(View* view, bool attachToLayout, LayoutAttachOrigin origin, bool reconcile) {
    if (view == nullptr || std::ranges::find(m_views, view) != m_views.end()) {
      return;
    }
    if (m_group != nullptr) {
      m_group->restoreLaunchWorkspace(*this);
    }
    m_views.push_back(view);
    // Occupancy and the window count are part of the IPC workspace listing, so every membership change pushes an event,
    // even on a static output, where reconciliation never adds or removes a workspace.
    m_context.session.events.changed(StateEvent::Workspaces);
    updateUrgent();
    const bool fs = view->role().currentFullscreen() || view->role().scheduledFullscreen();
    if (view->placement().pinned()) {
      // Cross-output moves have to rehome the pinned view onto the new output's clipped roots.
      view->placement().restorePinnedSceneParent();
    } else {
      view->stacking().setParent(fs ? fullscreenTree() : viewLayer(view->placement().tiled()));
    }
    m_floating.sync(view);
    applyVisibility();
    if (attachToLayout || m_layoutMode == LayoutMode::Stacking) {
      layoutAttach(view, std::nullopt, std::nullopt, origin);
    }
    if (attachToLayout
        && m_layoutMode != LayoutMode::Stacking
        && view->placement().floatedByStacking()
        && view->placement().floating()
        && !view->placement().pinned()) {
      view->placement().setFloating(false, false);
    }
    // A float joins no layout, so nothing below would mark the workspace for a pass; occupancy questions need one.
    markArrange();
    if (reconcile && m_group != nullptr) {
      m_group->reconcileDynamic();
    }
    view->ruleEffects().refreshState();
  }

  void Workspace::adoptPinnedViews(Workspace& from) {
    if (&from == this) {
      return;
    }
    std::vector<View*> pinned;
    std::ranges::copy_if(from.m_views, std::back_inserter(pinned), [](const View* view) {
      return view->placement().pinned();
    });
    for (View* view : pinned) {
      from.removeView(view, false);
      view->adoptWorkspace(*this);
      addView(view, false, LayoutAttachOrigin::ExistingView, false);
    }
    if (!pinned.empty()) {
      m_context.session.events.changed(StateEvent::Windows);
    }
  }

  View* Workspace::removeView(View* view, bool reconcile) {
    if (view == nullptr) {
      return nullptr;
    }
    if (!view->placement().pinned()) {
      const bool fs = view->role().currentFullscreen() || view->role().scheduledFullscreen();
      view->stacking().setParent(
          fs ? m_context.scene.roots.tree(SceneRoot::Fullscreen) : m_context.scene.roots.tree(SceneRoot::Windows)
      );
    }
    const bool focusedHere = m_focusedView == view;
    View* replacement = focusedHere ? m_focusMemory.successorOf(view) : nullptr;
    if (focusedHere) {
      // detachFromLayout() judges the survivor once the column is gone, so the note and the new focus land first.
      noteRemovalOfFocusedColumn(m_layout->columnOf(view));
      m_focusedView = replacement;
      m_context.session.events.changed(StateEvent::Workspaces);
    }
    detachFromLayout(view);
    if (std::erase(m_views, view) > 0) {
      m_context.session.events.changed(StateEvent::Workspaces);
    }
    view->setLayoutCovered(false);
    m_occupancy.forget(view);
    m_focusMemory.forget(view);
    m_namedColumns.forget(view);
    m_floating.forget(view);
    m_transition.forget(view);
    updateUrgent();
    if (focusedHere) {
      setFocusedView(replacement);
    } else {
      m_floating.restack();
      m_focusMemory.finishHandOver();
    }

    // Re-anchor the strip on whatever is focused now, the way every other focus-moving operation does. Fitting the
    // survivor prevents the old scroll offset from leaving it cut off at the left edge while empty space opens on the
    // right.
    ensureFocusedVisible();
    markArrange();
    if (reconcile && m_group != nullptr) {
      m_group->reconcileDynamic();
    }
    return replacement;
  }

  int Workspace::layoutAttachIndex(const View* view) const {
    int focusedColumn = m_layout->columnOf(m_focusedView);
    if (focusedColumn < 0) {
      for (const auto& entry : m_context.desktop.views.placementRoots()) {
        View* candidate = entry.get();
        if (candidate != view
            && candidate->mapped()
            && candidate->placement().tiled()
            && candidate->workspace() == this) {
          focusedColumn = m_layout->columnOf(candidate);
          if (focusedColumn >= 0) {
            break;
          }
        }
      }
    }
    return focusedColumn >= 0 ? focusedColumn + 1 : static_cast<int>(m_layout->columns().size());
  }

  void Workspace::exitFullscreenForIncomingView(const View* joining) {
    const FullscreenExitScope scope = m_layoutConfig.newExitsFullscreen;
    // The scope picks which kinds of arriving window are allowed to displace a fullscreen one; a joining window is
    // classified the way it will live on the workspace (pinned wins over floating over tiled).
    const auto joiningBit = static_cast<uint8_t>(
        joining->placement().pinned()      ? FullscreenExitScope::Pinned
            : joining->placement().tiled() ? FullscreenExitScope::Tiled
                                           : FullscreenExitScope::Floating
    );
    // A tiled arrival on a scrolling workspace opens beside the fullscreen column and the strip scrolls to it.
    if ((static_cast<uint8_t>(scope) & joiningBit) == 0
        || (m_layoutMode == LayoutMode::Scrolling && joiningBit == static_cast<uint8_t>(FullscreenExitScope::Tiled))) {
      return;
    }
    for (View* other : m_views) {
      if (other != joining && other->role().scheduledFullscreen()) {
        other->fullscreen().set(false);
      }
    }
  }

  void Workspace::insertIntoLayout(View* view) {
    const int index = layoutAttachIndex(view);
    if (DwindleLayout* dwindle = dwindleLayout(); dwindle != nullptr && m_layoutConfig.dwindle.newTowardCursor) {
      // The pointer only means something here while it is over this workspace as shown on its output.
      const DesktopOutput* shownOn = m_active && !m_context.overviewActive() ? output() : nullptr;
      const wlr_cursor* pointer = m_context.scene.outputs.pointer();
      if (shownOn != nullptr && pointer != nullptr && m_context.scene.outputs.at(pointer->x, pointer->y) == shownOn) {
        dwindle->insertViewToward(view, index, pointer->x, pointer->y);
        return;
      }
    }
    m_layout->insertView(view, index);
  }

  void Workspace::layoutAttach(
      View* view, std::optional<double> initialExtent, std::optional<int> initialExtentPx, LayoutAttachOrigin origin
  ) {
    if (view == nullptr || !view->mapped() || !view->placement().tiled() || m_layout->columnOf(view) >= 0) {
      return;
    }
    if (m_layoutMode == LayoutMode::Stacking) {
      if (origin == LayoutAttachOrigin::OpeningView) {
        view->placement().adoptStackingFloat();
      } else {
        view->placement().floatForStacking();
      }
      if (origin == LayoutAttachOrigin::OpeningView || origin == LayoutAttachOrigin::MovedView) {
        exitFullscreenForIncomingView(view);
      }
      return;
    }
    if (origin == LayoutAttachOrigin::OpeningView || origin == LayoutAttachOrigin::MovedView) {
      exitFullscreenForIncomingView(view);
      m_cover.end();
    }
    ScrollingLayout* scrolling = scrollingLayout();
    const bool joined = m_namedColumns.join(view);
    if (!joined) {
      insertIntoLayout(view);
    }
    // An opening window's rules can set how the column it opens in shows its windows.
    if (TabbedContainers* containers = m_layout->tabbedContainers();
        containers != nullptr && origin == LayoutAttachOrigin::OpeningView && view->openingRules().columnDisplay()) {
      containers->setTabbed(view, *view->openingRules().columnDisplay() == ColumnDisplay::Tabbed);
    }

    if (m_cover.possible()) {
      // These layouts share the output between tiles, so an existing edge maximize would cover the joining tile.
      for (View* other : m_views) {
        if (other != view && other->placement().tiled() && other->maximize().toEdges()) {
          other->maximize().setToEdges(false);
        }
      }
      // A tile moved from another workspace leaves its maximize there, as tile maximize does.
      if (origin == LayoutAttachOrigin::MovedView && view->maximize().toEdges()) {
        view->maximize().setToEdges(false, false);
      }
    }

    if (scrolling != nullptr && !joined) {
      const int column = scrolling->columnOf(view);
      if (initialExtentPx || initialExtent) {
        applyExtent(column, initialExtentPx, initialExtent);
      } else if (m_layoutConfig.scrolling.defaultExtentFraction) {
        scrolling->setWidthFraction(column, *m_layoutConfig.scrolling.defaultExtentFraction);
      } else {
        const wlr_box& geometry = view->role().geometry();
        const int primary = scrollingVertical() ? geometry.height : geometry.width;
        if (primary > 0) {
          // A client-chosen first width is one tile and never creates a wide column; wider extents come from
          // rules, window-set-*, and resize.
          scrolling->setWidthFromPixels(column, scrollViewportExtent(), std::min(primary, scrollViewportExtent()));
        }
      }
    }
    markArrange(true);
  }

  std::unique_ptr<Layout> Workspace::previewLayout() const {
    LayoutCapture capture = m_layout->captureState();
    std::unique_ptr<Layout> preview = createLayout(m_layout->mode());
    preview->setConfig(&m_layoutConfig);
    preview->setConstraints(&viewLayoutConstraints);
    if (capture.snapshot == nullptr || !preview->restoreState(*capture.snapshot, capture.members)) {
      kLog.error("failed to restore layout preview");
      return nullptr;
    }
    return preview;
  }

  Layout::InitialSize Workspace::initialMaximizedSize(View* view, const wlr_box& usable) const {
    std::unique_ptr<Layout> preview = previewLayout();
    if (preview == nullptr) {
      return m_layout->initialSize(usable, true, std::nullopt, std::nullopt, m_focusedView);
    }
    preview->insertView(view, layoutAttachIndex(view));
    if (scrollingLayout() == nullptr) {
      // A tile maximize names the view, not its column: a Master stack or tab group holds other views.
      preview->setMaximizedView(view);
    } else if (const int column = preview->columnOf(view); column >= 0 && !preview->isFullWidth(column)) {
      preview->toggleFullWidth(column);
    }
    preview->arrange(usable);
    const wlr_box target = preview->targetBox(view);
    return {.width = target.width, .height = target.height};
  }

  Workspace::ReleasedTile Workspace::releaseTile(View& view) {
    ReleasedTile released;
    if (m_layout->columnOf(&view) >= 0) {
      flushArrange();
      released.slot = m_projection.scrolledSlot(&view);
    }
    const int column = m_layout->columnOf(&view);
    if (const ScrollingLayout* scrolling = scrollingLayout(); scrolling != nullptr && column >= 0) {
      const Column& tile = scrolling->columns()[static_cast<size_t>(column)];
      released.extent = tile.savedWidthFrac > 0 ? tile.savedWidthFrac : tile.widthFrac;
      released.remaximize = tile.savedWidthFrac > 0;
    }
    if (column >= 0 && m_layout->isFullWidth(column)) {
      m_layout->clearFullWidthState(column);
      view.maximize().setState(false);
    }
    // Animated, so the reflow holds the remaining tiles until their clients redraw at the new size; unanimated, a
    // grown tile shows its old buffer centered in the larger box for a frame.
    layoutDetach(&view, true);
    return released;
  }

  void Workspace::applyExtent(int column, std::optional<int> extentPx, std::optional<double> extent) {
    ScrollingLayout* scrolling = scrollingLayout();
    if (extentPx) {
      scrolling->setWidthFromPixels(column, scrollViewportExtent(), *extentPx);
    } else if (extent) {
      scrolling->setWidthFraction(column, *extent);
    }
  }

  bool Workspace::restoreTileExtent(View& view, std::optional<int> extentPx, std::optional<double> extent) {
    const int column = scrollingLayout() != nullptr ? m_layout->columnOf(&view) : -1;
    if (column < 0) {
      return false;
    }
    if (m_namedColumns.setsExtent(&view)) {
      applyExtent(column, extentPx, extent);
    }
    return true;
  }

  void Workspace::rememberStripRest(const View& view) {
    if (ScrollingLayout* scrolling = placedStrip()) {
      scrolling->rememberStripRest(scrolling->columnOf(&view), scrollViewportExtent());
    }
  }

  void Workspace::presentTileChange(View& view, ArrangeTiming timing, bool animate, bool reveal) {
    if (ScrollingLayout* scrolling = reveal ? placedStrip() : nullptr) {
      scrolling->snapAcrossViewportFill(scrolling->columnOf(&view), scrollViewportExtent());
    }
    if (timing == ArrangeTiming::Now) {
      arrange(animate);
    } else {
      markArrange(animate);
    }
  }

  void Workspace::setColumnFullWidth(View& view, bool fullWidth, bool animate) {
    ScrollingLayout* scrolling = scrollingLayout();
    if (scrolling == nullptr) {
      m_cover.setMaximized(view, fullWidth, animate);
      return;
    }
    const int column = scrolling->columnOf(&view);
    if (column < 0 || scrolling->widthMaximized(column) == fullWidth) {
      view.maximize().setState(fullWidth);
      return;
    }
    const auto revealViewport =
        &view == m_focusedView && output() != nullptr ? std::optional{scrollViewportExtent()} : std::nullopt;
    if (fullWidth && revealViewport) {
      scrolling->rememberStripRest(column, *revealViewport);
    }
    // Apply title bar rules before restoring a vertical strip (see layout/maximize_vertical_title_bar).
    view.maximize().setState(fullWidth);
    scrolling->toggleFullWidth(column, revealViewport);
    if (!revealViewport) {
      reevaluateFocusedColumn();
    }
    markArrange(animate);
  }

  std::optional<double> Workspace::columnWidthFraction(const View& view) const {
    const ScrollingLayout* scrolling = scrollingLayout();
    const int column = scrolling != nullptr ? scrolling->columnOf(&view) : -1;
    return column >= 0 ? std::optional{scrolling->widthFraction(column)} : std::nullopt;
  }

  double Workspace::defaultColumnWidthFraction() const { return scrollingLayout()->widthFraction(-1); }

  void Workspace::setColumnExtent(View& view, std::optional<int> extentPx, std::optional<double> extent) {
    const int column = scrollingLayout() != nullptr ? m_layout->columnOf(&view) : -1;
    if (column >= 0) {
      applyExtent(column, extentPx, extent);
      markArrange();
    }
  }

  void Workspace::layoutDetach(View* view, bool animate) {
    detachFromLayout(view);
    // Removing the column can leave the offset past the end of the strip; clamp it now. Not done in arrange(), since a
    // touchpad swipe overscrolls on purpose and arranges every frame.
    clampScrollToRange();
    markArrange(animate);
  }

  int Workspace::scrollViewportExtent() const {
    const wlr_box usable = tiledArea();
    const int extent = scrollingVertical() ? usable.height : usable.width;
    return std::max(1, extent - 2 * m_layoutConfig.edgePad);
  }

  wlr_box Workspace::usableArea() const {
    const DesktopOutput* output = this->output();
    if (output == nullptr) {
      return {};
    }
    wlr_box area = output->usableArea();
    if (area.width <= 0 || area.height <= 0) {
      area = output->layoutBox();
    }
    return area;
  }

  wlr_box Workspace::tiledArea() const { return applyLayoutStruts(usableArea(), m_layoutConfig.struts); }

  void Workspace::detachFromLayout(View* view) {
    // Release the column-wide effect while the window still owns its column.
    view->alone().releaseColumnWide();
    ScrollingLayout* scrolling = scrollingLayout();
    // Measured before the removal, because it depends on where the column is.
    const double shift = scrolling != nullptr
        ? scrolling->scrollShiftForColumnRemoval(scrolling->columnOf(view), scrollViewportExtent())
        : 0.0;
    m_layout->removeView(view);
    // Outside the layout a window is never a tab; whatever presents it next finds it showing.
    m_tabs.released(view);
    m_reflow.detach(view);
    if (scrolling != nullptr && shift != 0.0) {
      scrolling->setScroll(scrolling->scroll() - shift);
    }
    if (scrolling != nullptr) {
      // The column that just left may have been the focused one. Its survivor is judged now, against the column that
      // took its place, which is the first moment that pair can be measured.
      scrolling->reevaluateAfterRemoval(scrolling->columnOf(m_focusedView), scrollViewportExtent());
    }
  }

  void Workspace::clampScrollToRange() {
    if (ScrollingLayout* scrolling = scrollingLayout()) {
      scrolling->clampScroll(scrollViewportExtent());
    }
  }

  void Workspace::markArrange(bool animate) {
    // Last mark wins, so a swipe's animated snap on release is not overridden by an unanimated motion mark in the same
    // frame.
    m_arrangeAnimate = animate;
    m_arrangePending = true;
    if (DesktopOutput* output = this->output()) {
      output->markDirty(Dirty::Layout);
    }
  }

  void Workspace::flushArrange() {
    if (m_arrangePending) {
      arrange(m_arrangeAnimate);
    }
  }

  std::unique_ptr<Layout> Workspace::previewArrangedLayout() const {
    auto preview = previewLayout();
    if (preview != nullptr) {
      preview->arrange(tiledArea());
    }
    return preview;
  }

  void Workspace::arrange(bool animate) {
    // Clearing here, rather than only in flushArrange, is what makes mixing the two safe: a direct arrange() satisfies
    // whatever was marked earlier in the frame, so the flush does not repeat it.
    m_arrangePending = false;
    const WorkspaceReflow::ArrangeScope scope(m_reflow);
    m_occupancy.refreshRules();
    // Column membership and floating fullscreen windows determine whether the focused tile is lifted.
    if (m_focusedView != nullptr) {
      m_focusedView->stacking().syncTransientParent();
    }
    // Layout math and client configures must run even for hidden workspaces: clients (games especially) change
    // fullscreen state while another workspace is active, and skipping the configure here leaves them with a stale size
    // (fullscreen at tile size, windowed at output size, ...).
    const DesktopOutput* output = this->output();
    if (output == nullptr) {
      return;
    }
    wlr_box usable = output->usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      wlr_output_layout_get_box(m_context.scene.outputs.layout(), output->wlr(), &usable);
    }
    if (usable.width <= 0 || usable.height <= 0) {
      return;
    }
    if (m_scratchpad) {
      // An output clips its own view root, so a tiling scratchpad gets the same clip to keep its strip on its output.
      // Floating scratchpad windows keep straddling outputs.
      const wlr_box clip = m_layoutMode == LayoutMode::Stacking ? wlr_box{} : output->layoutBox();
      wlr_scene_tree_set_clip(m_trees.windows(), &clip);
    }

    // A changed exclusive zone changes the fullscreen lane's bleed and snap position.
    if (m_focusedView != nullptr
        && m_focusedView->role().scheduledFullscreen()
        && !wlr_box_equal(&usable, &m_projection.lastArea())) {
      ensureFocusedVisible();
    }
    m_layout->arrange(applyLayoutStruts(usable, m_layoutConfig.struts));
    // Tab visibility follows the layout on hidden workspaces too, so a workspace always comes back showing the right
    // tabs.
    m_tabs.sync();
    // A maximized float keeps the margin a maximized tile keeps, so it follows every change an arrange follows: gap,
    // border, struts, and the usable area.
    for (View* view : m_views) {
      if (!view->placement().tiled()) {
        view->floatingGeometry().refitMaximized();
        view->region().refit();
      }
    }
    // The map-time IPC event can fire before this arrange runs, leaving the previous window positions in the listing.
    // Re-emit now that the layout boxes are settled; the event pacer caps this at one per interval.
    m_context.session.events.changed(StateEvent::Windows);
    m_projection.present(usable, animate);
    if (m_context.overviewActive()) {
      m_context.desktop.overview.onWorkspaceArranged(this);
    }
    m_cover.sync();
  }

  bool Workspace::inTabGroup(const View* view) const {
    const int column = m_layout->columnOf(view);
    return column >= 0 && tabGroupOf(m_layout->columns()[static_cast<size_t>(column)], view) != nullptr;
  }

  void Workspace::ensureFocusedVisible() {
    if (ScrollingLayout* scrolling = placedStrip()) {
      scrolling->ensureVisible(scrolling->columnOf(m_focusedView), scrollViewportExtent());
    }
  }

  void Workspace::activateFocusedColumn() {
    if (ScrollingLayout* scrolling = placedStrip()) {
      scrolling->activateColumn(scrolling->columnOf(m_focusedView), scrollViewportExtent());
    }
  }

  void Workspace::reevaluateFocusedColumn() {
    if (ScrollingLayout* scrolling = placedStrip()) {
      scrolling->reevaluateColumn(scrolling->columnOf(m_focusedView), scrollViewportExtent());
    }
  }

  void Workspace::revealMovedFocusedColumn(int previousColumn) {
    if (ScrollingLayout* scrolling = placedStrip()) {
      scrolling->activateColumn(scrolling->columnOf(m_focusedView), scrollViewportExtent(), previousColumn);
    }
  }

  void Workspace::noteRemovalOfFocusedColumn(int columnIndex) {
    if (ScrollingLayout* scrolling = scrollingLayout()) {
      scrolling->noteRemovalOfFocusedColumn(columnIndex);
    }
  }

  double Workspace::scrollFractionToReveal(const View* view) const {
    const ScrollingLayout* scrolling = output() != nullptr ? scrollingLayout() : nullptr;
    return scrolling != nullptr
        ? scrolling->scrollAmountToEnsureVisible(scrolling->columnOf(view), scrollViewportExtent())
        : 0.0;
  }

  void Workspace::applyVisibility() {
    // ScratchpadManager owns the visibility of a scratchpad's windows.
    if (m_scratchpad) {
      return;
    }
    for (View* view : m_views) {
      if (view->placement().pinned()) {
        continue;
      }
      view->setOnActiveWorkspace(m_active);
      // Persistent resting state: an inactive workspace keeps its nodes disabled so the shared scene never renders them
      // on any output. Active (and in-transition) views are enabled + clipped to their home output by
      // the projection (arrange / slide).
      if (!m_active && !m_transition.active() && !view->dragPresentationOwnsVisibility()) {
        view->setNodeEnabled(false);
      }
    }
  }

  void Workspace::overrideLayoutMode(LayoutMode mode) {
    m_layoutModeOverride = mode;
    ResolvedLayoutConfig copy = m_layoutConfig;
    copy.mode = mode;
    applyLayoutConfig(std::move(copy));
  }

  void Workspace::rename(std::string name, size_t index, bool named) {
    bool changed = false;
    if (m_name != name) {
      m_name = std::move(name);
      m_handle.setName(m_name);
      changed = true;
    }
    if (m_named != named) {
      m_named = named;
      changed = true;
    }
    if (m_index != index) {
      m_index = index;
      m_handle.setIndex(m_index);
      changed = true;
    }
    if (changed) {
      // Position changes can alter rules without moving a window; each refresh also covers its attached dialogs.
      for (View* view : m_views) {
        view->ruleEffects().refreshState();
      }
      m_context.session.events.changed(StateEvent::Workspaces);
    }
  }

  void Workspace::applyLayoutConfig(ResolvedLayoutConfig layoutConfig) {
    const bool centerFocusedChanged = m_layoutConfig.scrolling.centerFocused != layoutConfig.scrolling.centerFocused;
    const bool underfullStripChanged = m_layoutConfig.scrolling.underfullStrip != layoutConfig.scrolling.underfullStrip;
    const bool strutsChanged = m_layoutConfig.struts != layoutConfig.struts;
    const bool directionChanged = m_layoutConfig.scrolling.direction != layoutConfig.scrolling.direction;
    // When moving to/from scrolling, the current extents are remembered/restored.
    // These flags check whether those operations are required.
    const bool isMovingFromScroll =
        (m_layoutMode == LayoutMode::Scrolling && layoutConfig.mode != LayoutMode::Scrolling);
    const bool isMovingToScroll = (m_layoutMode != LayoutMode::Scrolling && layoutConfig.mode == LayoutMode::Scrolling);
    const bool fromStacking = m_layoutMode == LayoutMode::Stacking;
    m_layoutConfig = std::move(layoutConfig);
    // The event payload is built when the idle runs, so scheduling here reports the mode this call installs, whether
    // it reconfigures the existing layout or replaces it below.
    m_context.session.events.changed(StateEvent::Workspaces);
    if (m_layout != nullptr && m_layout->mode() == m_layoutConfig.mode) {
      m_layout->setConfig(&m_layoutConfig);
      m_layout->setConstraints(&viewLayoutConstraints);
      if (ScrollingLayout* scrolling = scrollingLayout(); scrolling != nullptr) {
        const int focusedColumn = m_focusedView != nullptr ? scrolling->columnOf(m_focusedView) : -1;
        const bool reconcile = centerFocusedChanged
            || strutsChanged
            || directionChanged
            || (underfullStripChanged && scrolling->isUnderfull(scrollViewportExtent()));
        if (reconcile && focusedColumn >= 0) {
          scrolling->reconcileFocusedColumn(focusedColumn, scrollViewportExtent());
        } else if (reconcile) {
          clampScrollToRange();
        }
      }
      markArrange(true);
      m_context.pointer.dropTargetsChanged();
      return;
    }
    // The members leave one layout and join another; the next arrange carries them there from their current boxes.
    m_reflow.finish();
    // Remember each column's extent on its leading view; the other members join the new layout without one.
    if (isMovingFromScroll) {
      for (const Column& column : scrollingLayout()->columns()) {
        for (View* view : column.views) {
          view->placement().setSavedScrollingExtent({});
        }
        if (!column.views.empty()) {
          column.views.front()->placement().setSavedScrollingExtent(
              {.px = std::nullopt, .fraction = column.savedWidthFrac > 0 ? column.savedWidthFrac : column.widthFrac}
          );
        }
      }
    }
    std::vector<View*> tiledViews;
    for (View* view : m_views) {
      if (m_layout != nullptr && m_layout->columnOf(view) >= 0) {
        tiledViews.push_back(view);
      }
    }
    if (m_layoutConfig.mode == LayoutMode::Stacking) {
      for (View* view : tiledViews) {
        view->placement().floatForStacking();
      }
      tiledViews.clear();
    } else {
      for (View* view : tiledViews) {
        m_layout->removeView(view);
      }
    }
    m_layoutMode = m_layoutConfig.mode;
    m_layout = createLayout(m_layoutMode);
    m_layout->setConfig(&m_layoutConfig);
    m_layout->setConstraints(&viewLayoutConstraints);
    for (View* view : tiledViews) {
      m_layout->insertView(view, static_cast<int>(m_layout->columns().size()));
    }
    if (m_cover.possible()) {
      // Scrolling allows several edge maximizes; here one tile covers the others, so only the focused one keeps it.
      for (View* view : tiledViews) {
        if (view != m_focusedView && view->maximize().toEdges()) {
          view->maximize().setToEdges(false, false);
        }
      }
    }
    if (fromStacking) {
      const std::vector<View*> floats = m_floating.order();
      for (View* view : floats) {
        view->region().forget();
        if (view->placement().floatedByStacking()
            && view->placement().floating()
            && !view->placement().pinned()
            && view->mapped()) {
          view->placement().setFloating(false, false);
        }
      }
    }
    // Restore previous extents
    if (isMovingToScroll) {
      ScrollingLayout* scrolling = scrollingLayout();
      for (int i = 0; i < static_cast<int>(scrolling->columns().size()); ++i) {
        View* view = scrolling->columns()[static_cast<size_t>(i)].views.front();
        const SavedScrollingExtent saved = view->placement().savedScrollingExtent();
        if (saved.px) {
          scrolling->setWidthFromPixels(i, scrollViewportExtent(), *saved.px);
        } else if (saved.fraction) {
          scrolling->setWidthFraction(i, *saved.fraction);
        }
        view->placement().setSavedScrollingExtent({});
      }
      if (m_focusedView != nullptr) {
        scrolling->ensureVisible(scrolling->columnOf(m_focusedView), scrollViewportExtent());
      }
    }
    for (View* view : m_views) {
      view->ruleEffects().refreshState();
    }
    markArrange();
    m_context.pointer.dropTargetsChanged();
  }

} // namespace umbriel
