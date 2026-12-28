#include "config/config.h"
#include "config/resolve.h"
#include "core/log.h"
#include "core/tracy.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "input/toplevel_drag.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "output/identity.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/ssd_frame.h"
#include "scene/surface_blur.h"
#include "server/ipc.h"
#include "server/server.h"
#include "view/view.h"
extern "C" {
#include <umbrielfx/render/effect.h>
}
#include "view/scratchpad_inheritance.h"
#include "view/size_hints.h"
#include "view/view_internal.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <set>
#include <utility>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace umbriel {
  namespace {
    constexpr Logger kLog("view");
    // Distance the built-in windows_in "slide" style starts an opener below its resting position.
    constexpr int kOpenSlidePx = 60;

    constexpr int contentTypePriority(ContentType type) {
      switch (type) {
      case ContentType::Game:
        return 3;
      case ContentType::Video:
        return 2;
      case ContentType::Photo:
        return 1;
      case ContentType::None:
        return 0;
      }
      return 0;
    }

    View* tiledViewAtLayoutPoint(Workspace& workspace, double lx, double ly) {
      for (const Column& column : workspace.layout().columns()) {
        for (View* candidate : column.views) {
          if (candidate == nullptr || !candidate->mapped() || !candidate->tiled() || hiddenTab(column, candidate)) {
            continue;
          }
          const wlr_box target = workspace.presentedTiledBox(candidate);
          if (target.width > 0 && target.height > 0 && wlr_box_contains_point(&target, lx, ly)) {
            return candidate;
          }
        }
      }
      return nullptr;
    }
  } // namespace

  using view_detail::removeListener;
  using view_detail::toplevelSurfaceTreeNode;
  using view_detail::windowRuleWorkspace;
  using view_detail::windowRuleWorkspaceGroup;

  void View::watchViewSurfaceTree(wlr_surface* root, wlr_subsurface* attachment) {
    if (root == nullptr) {
      return;
    }
    watchViewSurface(root, attachment);

    wlr_subsurface* child;
    wl_list_for_each(child, &root->current.subsurfaces_below, current.link) {
      watchViewSurfaceTree(child->surface, child);
    }
    wl_list_for_each(child, &root->current.subsurfaces_above, current.link) {
      watchViewSurfaceTree(child->surface, child);
    }
  }

  void View::watchViewSurface(wlr_surface* surface, wlr_subsurface* attachment) {
    if (surface == nullptr) {
      return;
    }

    const auto existing =
        std::ranges::find_if(m_viewSurfaceWatches, [surface](const auto& watch) { return watch->surface == surface; });
    if (existing != m_viewSurfaceWatches.end()) {
      ViewSurfaceWatch& watch = **existing;
      if (watch.subsurface == nullptr && attachment != nullptr) {
        watch.subsurface = attachment;
        watch.subsurfaceDestroy.notify = onViewSubsurfaceDestroy;
        wl_signal_add(&attachment->events.destroy, &watch.subsurfaceDestroy);
      }
      return;
    }

    auto watch = std::make_unique<ViewSurfaceWatch>();
    watch->view = this;
    watch->surface = surface;
    watch->subsurface = attachment;
    watch->contentType = m_server->surfaceContentType(surface);
    watch->commit.notify = onViewSurfaceCommit;
    wl_signal_add(&surface->events.commit, &watch->commit);
    watch->newSubsurface.notify = onViewSurfaceNewSubsurface;
    wl_signal_add(&surface->events.new_subsurface, &watch->newSubsurface);
    if (watch->subsurface != nullptr) {
      watch->subsurfaceDestroy.notify = onViewSubsurfaceDestroy;
      wl_signal_add(&watch->subsurface->events.destroy, &watch->subsurfaceDestroy);
    }
    watch->destroy.notify = onViewSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &watch->destroy);
    m_viewSurfaceWatches.push_back(std::move(watch));
  }

  void View::clearViewSurfaceWatches() {
    for (const auto& watch : m_viewSurfaceWatches) {
      wl_list_remove(&watch->commit.link);
      wl_list_remove(&watch->newSubsurface.link);
      if (watch->subsurface != nullptr) {
        wl_list_remove(&watch->subsurfaceDestroy.link);
      }
      wl_list_remove(&watch->destroy.link);
    }
    m_viewSurfaceWatches.clear();
  }

  void View::onMap(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_map);
    self->handleMap();
  }

  void View::onUnmap(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_unmap);
    self->handleUnmap();
  }

  void View::onRootSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_rootSurfaceDestroy);
    wl_list_remove(&self->m_rootSurfaceDestroy.link);
    self->m_rootSurfaceDestroy.link.next = nullptr;
    self->m_rootSurfaceDestroy.link.prev = nullptr;
  }

  void View::onCommit(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_commit);
    self->applyPendingXdgToplevelIcon();
    self->handleCommit();
  }

  void View::onConfigure(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_configure);
    // A client that draws only on frame callbacks needs one to commit the new state, even while nothing draws it.
    self->m_server->armBackgroundFrameTimer();
  }

  void View::onViewSurfaceCommit(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, commit);
    watch->view->syncContentType(watch->surface);
    watch->view->syncClientBlur(watch->surface);
  }

  void View::onViewSurfaceNewSubsurface(wl_listener* listener, void* data) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, newSubsurface);
    auto* subsurface = static_cast<wlr_subsurface*>(data);
    watch->view->watchViewSurfaceTree(subsurface->surface, subsurface);
    watch->view->syncContentType();
  }

  void View::onViewSubsurfaceDestroy(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, subsurfaceDestroy);
    watch->subsurface = nullptr;
    wl_list_remove(&watch->subsurfaceDestroy.link);
    watch->view->syncContentType();
  }

  void View::onViewSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    ViewSurfaceWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    View* view = watch->view;
    wl_list_remove(&watch->commit.link);
    wl_list_remove(&watch->newSubsurface.link);
    if (watch->subsurface != nullptr) {
      wl_list_remove(&watch->subsurfaceDestroy.link);
    }
    wl_list_remove(&watch->destroy.link);
    std::erase_if(view->m_viewSurfaceWatches, [watch](const auto& candidate) { return candidate.get() == watch; });
  }

  void View::onDestroy(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_destroy);
    self->roleDestroyed();
  }

  Output* View::preferredOpeningOutput(const ResolvedWindowRule& rule) const {
    if (!rule.defaultOutput && !rule.defaultWorkspace && !rule.defaultScratchpad) {
      if (Output* requested = requestedFullscreenOutput()) {
        return requested;
      }
    }
    return m_server->outputFromWlr(m_server->preferredOutput());
  }

  std::string_view View::openingScratchpadName(const ResolvedWindowRule& rule, const View* scratchpadSource) const {
    if (rule.defaultScratchpad) {
      return *rule.defaultScratchpad;
    }
    if (m_launchPlacementPending
        && !rule.defaultOutput
        && !rule.defaultWorkspace
        && !rule.defaultPinned.value_or(false)) {
      return m_launchScratchpad;
    }
    if (scratchpadSource != nullptr && allowsScratchpadInheritance(rule)) {
      return m_server->scratchpadManager()->nameFor(scratchpadSource);
    }
    return {};
  }

  Output* View::predictedRuleOutput(const ResolvedWindowRule& rule, const View* scratchpadSource) const {
    // Before map a requested parent stands in for the attachment.
    if (attached()) {
      return currentOutput();
    }
    if (openingParented() && (config().general.attachModalDialogs || positionedXwaylandUtility())) {
      if (const View* parent = shellParent(); parent != nullptr) {
        return parent->currentOutput();
      }
    }
    Output* preferred = preferredOpeningOutput(rule);
    const bool launchRuleOverride = m_launchPlacementPending
        && (rule.defaultOutput.has_value() || rule.defaultWorkspace.has_value() || rule.defaultScratchpad.has_value());
    Workspace* target = nullptr;
    if (!launchRuleOverride) {
      if (m_workspace != nullptr) {
        target = m_workspace;
      } else if (m_launchWorkspace != nullptr && m_launchWorkspace->workspace != nullptr) {
        target = m_launchWorkspace->workspace;
      }
    }
    if (target == nullptr) {
      WorkspaceGroup* preferredGroup = preferred != nullptr ? preferred->workspaceGroup() : nullptr;
      WorkspaceGroup* group = windowRuleWorkspaceGroup(*m_server, rule, preferredGroup);
      target = windowRuleWorkspace(group, rule);
    }
    Output* output = target != nullptr && target->group() != nullptr ? target->group()->output() : preferred;
    ScratchpadManager* scratchpadManager = m_server->scratchpadManager();
    const std::string_view scratchpad = openingScratchpadName(rule, scratchpadSource);
    if (!scratchpad.empty() && scratchpadManager != nullptr && scratchpadManager->hasScratchpad(scratchpad)) {
      output = scratchpadManager->presentationOutput(scratchpad, output);
    }
    return output;
  }

  ResolvedWindowRule View::resolveRulesForOpening(WindowRuleState state, const View* scratchpadSource) const {
    const auto resolveForOutput = [&](const Output* output) {
      std::optional<OutputIdentity> identity;
      if (output != nullptr) {
        identity = output->identity();
      }
      return resolveWindowRules(
          config(), ruleText(appId()), ruleText(title()), m_xdgTag, m_contentType, state, m_server->uptimeMs(),
          identity ? &*identity : nullptr
      );
    };

    // The first pass runs without an output: the placement rules alone pick where the window opens, which is the
    // output `match.output` then tests. Follow the placement each resolution predicts until it settles. Configs whose
    // output rules move the window in a circle have no fixed point, so remember the first move and fall back to the
    // rules on its destination with that move's placement fields preserved.
    Output* openingOutput = predictedRuleOutput(resolveForOutput(nullptr), scratchpadSource);
    Output* current = openingOutput;
    std::set<Output*> visited;
    ResolvedWindowRule openingRule;
    Output* openingDestination = nullptr;
    while (true) {
      if (!visited.insert(current).second) {
        break;
      }
      ResolvedWindowRule candidate = resolveForOutput(current);
      Output* next = predictedRuleOutput(candidate, scratchpadSource);
      if (current == openingOutput) {
        openingRule = candidate;
        openingDestination = next;
      }
      if (next == current) {
        return candidate;
      }
      if (visited.contains(next)) {
        break;
      }
      current = next;
    }

    ResolvedWindowRule fallback = resolveForOutput(openingDestination);
    fallback.defaultOutput = openingRule.defaultOutput;
    fallback.defaultWorkspace = openingRule.defaultWorkspace;
    fallback.defaultScratchpad = openingRule.defaultScratchpad;
    fallback.defaultPinned = openingRule.defaultPinned;
    fallback.inheritScratchpad = openingRule.inheritScratchpad;
    return fallback;
  }

  // Save the defaults in their original units until the first switch between tiled and floating.
  void View::rememberOpeningGeometry(const ResolvedWindowRule& rule, bool tiled) {
    if (tiled) {
      m_pendingFloatingWidthPx = rule.defaultFloatingWidthPx;
      m_pendingFloatingHeightPx = rule.defaultFloatingHeightPx;
      m_pendingFloatingWidth = rule.defaultFloatingWidth;
      m_pendingFloatingHeight = rule.defaultFloatingHeight;
      m_pendingFloatingPosition = rule.defaultPosition;
    } else {
      m_savedScrollingExtentPx = rule.defaultScrollingExtentPx;
      m_savedScrollingExtent = rule.defaultScrollingExtent;
    }
  }

  void View::clearOpeningGeometry() {
    m_pendingFloatingWidthPx.reset();
    m_pendingFloatingHeightPx.reset();
    m_pendingFloatingWidth.reset();
    m_pendingFloatingHeight.reset();
    m_pendingFloatingPosition.reset();
    m_savedScrollingExtentPx.reset();
    m_savedScrollingExtent.reset();
  }

  // The first buffer can answer a configure for a different placement. Drop only provisional state here, before
  // the workspace chooses a scene tree. Ordinary map placement and the actual layout apply their own rules below.
  void View::reconcileOpeningScratchpadState(const ResolvedWindowRule& rule, bool inheriting) {
    // setWorkspace can consume a tile's pending floating defaults immediately on a floating arrival.
    clearOpeningGeometry();
    const bool keepFullscreen = rule.defaultFullscreen.value_or(false) || (!inheriting && requestedFullscreen());
    const bool keepMaximized = rule.defaultMaximizeToEdges.value_or(false)
        || (!inheriting
            && ((!openingParented() && rule.defaultMaximize.value_or(false))
                || (config().general.honorRestoredMaximize && requestedMaximized())));
    const bool cancelFullscreen = scheduledFullscreen() && !keepFullscreen;
    const bool cancelMaximize = scheduledMaximized() && !keepMaximized;
    if (inheriting && m_windowedFullscreen) {
      setWindowedFullscreen(false);
    }
    if (cancelFullscreen) {
      setFullscreenState(false);
      // currentFullscreen() still sees the client's first buffer until it acknowledges this correction.
      m_windowedFullscreenExitSerial = m_toplevel->base->scheduled_serial;
    }
    if (cancelMaximize) {
      setMaximizedState(false);
    }
    if (cancelFullscreen || cancelMaximize) {
      clearFloatingSizeRequest();
    }
    // Re-evaluate lone-window policy on the actual layout. Unwinding the old seed after floating placement would
    // recenter a window that already received its final default_position.
    m_aloneOpeningSeed = AloneSeed::None;
  }

  void View::handleMap() {
    m_hasEverMapped = true;
    // The XDG map signal is emitted before the root surface commit signal.
    // Refresh only the root cache here, then let each descendant's own commit
    // keep its cached double-buffered state authoritative.
    syncContentType(rootSurface());
    applyPendingXdgToplevelIcon();
    const bool utility = xwayland() && wantsAttach();
    if (m_xsurface != nullptr) {
      updateUtilityOffset();
      if (utility && shellParent() == nullptr) {
        const XwaylandRegion region = m_server->xwayland()->outputs().regionAtX(m_xsurface->x, m_xsurface->y);
        setPosition(region.toLayoutX(m_xsurface->x), region.toLayoutY(m_xsurface->y));
      }
      // X11 has no initial-commit handshake: send the opening configure now. The first buffer is presented through
      // committedContentBox() until the client redraws at the configured size. A tool already has its client size.
      handleCommit(!utility);
    }
    const auto openingFloatingRuleSize = std::exchange(m_openingFloatingRuleSize, std::array<int, 2>{});
    m_mapped = true;
    // A remap can keep its hidden place, so no visibility change would schedule this.
    m_server->scheduleSuspensionSync();
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      m_workspace->group()->restoreLaunchWorkspace(*m_workspace);
    }
    m_effects.resetSlots();
    m_tiledOpeningDeferred = false;
    m_heldSnapshotMasked = false;
    m_presentedTiledBox = {};
    m_acceptClientMaximizeRequests = config().general.honorRestoredMaximize;
    // Firefox often re-assert session maximize after map. With honor off, consume that one request so
    // it cannot override alone/default opening policy; later maximize requests stay valid.
    if (config().general.honorRestoredMaximize) {
      m_consumeRestoredMaximizeRequest = false;
    } else if (requestedMaximized()) {
      m_consumeRestoredMaximizeRequest = true;
    }
    m_acceptClientMaximizeIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_server->display()), onAcceptClientMaximizeRequests, this);
    if (m_acceptClientMaximizeIdle == nullptr) {
      kLog.error("failed to register opening maximize idle source");
      m_acceptClientMaximizeRequests = true;
    }
    m_server->scheduleIpcWindowsEvent();
    // The workspace listing counts mapped windows.
    m_server->scheduleIpcWorkspacesEvent();
    m_tiled = looksTiled();
    const wlr_box& mapGeo = geometryBox();
    m_presentation.setSize(mapGeo.width, mapGeo.height);
    resetSurfaceClip();

    // Resolve opening rules before startup focus and placement can change
    // state-based matches. Dynamic rules use the live state later.
    m_initialRuleState = ruleState();
    m_initialRuleState.focused = false;
    m_initialRuleState.alone = false;
    // Use the same keyboard focus for output matching and admission, even if the pointer is on another output.
    const bool draggedToplevel = m_server->seat()->toplevelDrags().attached(m_toplevel);
    const View* scratchpadSource = utility ? nullptr : focusedScratchpadSource();
    const bool predictedInheritance = std::exchange(m_openingInheritedScratchpad, false);
    ResolvedWindowRule rule = resolveRulesForOpening(m_initialRuleState, scratchpadSource);
    if (m_toplevel != nullptr
        && (predictedInheritance || scratchpadSource != nullptr)
        && (m_initialRuleState.fullscreen || m_initialRuleState.maximized)) {
      // A compositor default from the first configure must not match a state condition on the new destination.
      WindowRuleState state = m_initialRuleState;
      state.fullscreen = state.fullscreen && requestedFullscreen();
      state.maximized = state.maximized && config().general.honorRestoredMaximize && requestedMaximized();
      ResolvedWindowRule candidate = resolveRulesForOpening(state, scratchpadSource);
      if (predictedInheritance || allowsScratchpadInheritance(rule) || allowsScratchpadInheritance(candidate)) {
        m_initialRuleState = state;
        rule = std::move(candidate);
      }
    }
    const bool inheriting = scratchpadSource != nullptr && allowsScratchpadInheritance(rule);
    const bool checkPeerPlacement = m_toplevel != nullptr && (predictedInheritance || inheriting);
    // spawn-floating acts as a default_floating rule; an explicit default_floating rule decides instead.
    if (m_launchFloating && !rule.defaultFloating) {
      rule.defaultFloating = true;
    }
    m_initialRules = rule;
    m_initialRuleHistory.clear();
    m_initialRuleHistory.push_back(rule);
    m_initialRulesAppId = ruleText(appId());
    m_initialRulesTitle = ruleText(title());
    m_initialRulesXdgTag = m_xdgTag;
    m_initialRulesContentType = m_contentType;
    m_namedScrollingColumnName = rule.defaultScrollingColumn;
    m_namedScrollingColumnOrder = rule.defaultScrollingColumnOrder;
    m_ruleColumnDisplay = rule.defaultColumnDisplay;
    const bool launchRuleOverride = m_launchPlacementPending
        && (rule.defaultOutput.has_value() || rule.defaultWorkspace.has_value() || rule.defaultScratchpad.has_value());
    if (rule.defaultFloating) {
      m_tiled = !*rule.defaultFloating;
    }
    const bool restoreTiled = m_tiled;
    // App-wide tiling rules must not turn a tool into an independent column while its owner maps.
    if (draggedToplevel || passiveXwaylandUtility() || utility) {
      m_tiled = false;
    }
    if (checkPeerPlacement) {
      reconcileOpeningScratchpadState(rule, inheriting);
    }
    // Unsettled when any rule uses a title pattern: the first handleSetTitle after map re-applies disruptive effects
    // with the real title, even if the client mapped with a placeholder.
    m_initialTitleRulesSettled = !anyWindowRuleHasTitlePattern(config());
    m_initialContentTypeRulesSettled = m_contentType != ContentType::None
        || std::ranges::none_of(config().windowRules,
                                [](const WindowRule& candidate) { return candidate.matchContentType.has_value(); });

    showDecorations(!scheduledFullscreen());

    reconcileAttachment();
    // Only independent windows apply opening placement rules, including maximize and fullscreen.
    const bool placed = !attached() && !utility;
    // Attaching even briefly to the pointer's workspace can displace an unrelated fullscreen or maximized tile.
    const bool inheritedFromApp = placed && inheritScratchpadFromFocusedApp(scratchpadSource, restoreTiled);
    // A tool that maps first still needs a temporary workspace while it waits for its owner.
    if (!attached() && !inheritedFromApp) {
      Workspace* launchWorkspace = m_launchWorkspace != nullptr ? m_launchWorkspace->workspace : nullptr;
      if (!launchRuleOverride && m_workspace == nullptr && launchWorkspace != nullptr) {
        setWorkspace(launchWorkspace, false, LayoutAttachOrigin::OpeningView);
      } else if (launchRuleOverride && m_workspace != nullptr) {
        setWorkspace(nullptr, false);
      }
      if (m_workspace != nullptr) {
        if (!rule.defaultScratchpad) {
          registerOpeningAloneColumn();
        }
        m_workspace->layoutAttach(
            this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, LayoutAttachOrigin::OpeningView
        );
      } else if (!attachToAvailableWorkspace(rule, LayoutAttachOrigin::OpeningView)) {
        setOnActiveWorkspace(true);
      }
    }
    bool assignedScratchpad = inheritedFromApp;
    if (placed && rule.defaultScratchpad) {
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
          scratchpad != nullptr && scratchpad->hasScratchpad(*rule.defaultScratchpad)) {
        Workspace* restoreWorkspace = m_workspace;
        Output* restoreOutput = restoreWorkspace != nullptr && restoreWorkspace->group() != nullptr
            ? restoreWorkspace->group()->output()
            : currentOutput();
        assignedScratchpad = scratchpad->assignAutomatic(
            this, *rule.defaultScratchpad, restoreOutput,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = restoreOutput,
                .restoreWorkspace = restoreWorkspace,
                .focusOrigin = restoreOutput,
                .restoreTiled = restoreTiled,
                .updateRestoreLocation = true,
            }
        );
        if (assignedScratchpad && rule.defaultFocused.value_or(false)) {
          scratchpad->summon(*rule.defaultScratchpad, restoreOutput, this);
        }
      }
    }
    if (placed && !assignedScratchpad) {
      assignedScratchpad = inheritScratchpadFromParent(restoreTiled);
    }
    bool assignedLaunchScratchpad = false;
    if (placed
        && !assignedScratchpad
        && m_launchPlacementPending
        && !launchRuleOverride
        && !m_launchScratchpad.empty()
        && !rule.defaultPinned.value_or(false)) {
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
        Workspace* restoreWorkspace = m_workspace;
        Output* restoreOutput = restoreWorkspace != nullptr && restoreWorkspace->group() != nullptr
            ? restoreWorkspace->group()->output()
            : currentOutput();
        assignedLaunchScratchpad = scratchpad->assignAutomatic(
            this, m_launchScratchpad, restoreOutput,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = restoreOutput,
                .restoreWorkspace = restoreWorkspace,
                .focusOrigin = restoreOutput,
                .restoreTiled = restoreTiled,
                .updateRestoreLocation = true,
            }
        );
        if (assignedLaunchScratchpad && scratchpad->activeOn(restoreOutput) == m_launchScratchpad) {
          scratchpad->summon(m_launchScratchpad, restoreOutput, this);
        }
        assignedScratchpad = assignedLaunchScratchpad;
      }
    }
    if (assignedScratchpad) {
      applyOpeningColumnExtent(rule);
    }
    if (placed && !assignedScratchpad && rule.defaultPinned && *rule.defaultPinned) {
      setPinned(true, false);
    }
    if (checkPeerPlacement && placed) {
      // Stacking may have made the window floating during admission.
      rememberOpeningGeometry(rule, m_tiled);
      const bool tiledEdges = m_tiled || config().appearance.preferNoCsd;
      if (tiledEdges != (m_toplevel->scheduled.tiled != 0)) {
        setTiledState(tiledEdges ? WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT : 0);
      }
    }
    std::optional<std::array<int, 2>> mapFloatingSize;
    if (placed && !m_tiled && !scheduledFullscreen() && !scheduledMaximized()) {
      // The title can select a different rule after the opening configure but before the first buffer maps.
      // Preserve the client's committed size on axes whose rule dimensions were already configured.
      const auto size = floatingRuleSize(rule, floatingUsableArea());
      const bool resizeWidth = size[0] > 0 && size[0] != openingFloatingRuleSize[0];
      const bool resizeHeight = size[1] > 0 && size[1] != openingFloatingRuleSize[1];
      if (resizeWidth || resizeHeight) {
        mapFloatingSize = {resizeWidth ? size[0] : mapGeo.width, resizeHeight ? size[1] : mapGeo.height};
        requestFloatingSize((*mapFloatingSize)[0], (*mapFloatingSize)[1]);
      } else if (checkPeerPlacement && size[0] == 0 && size[1] == 0) {
        // Track the reset by serial so the mapping commit cannot replace it with the predicted buffer size.
        if (const auto scheduled = scheduledSize(); scheduled.width > 0 || scheduled.height > 0) {
          requestFloatingSize(0, 0);
          // Place this buffer as-is so stacking waits for the client's reply before fitting an oversized float.
          mapFloatingSize = {mapGeo.width, mapGeo.height};
        }
      }
    }
    if (!m_tiled && !utility) {
      placeInUsableArea(rule.defaultPosition, mapFloatingSize);
      // Enable + clip the float against its home output now that per-output
      // visibility is resolved data-side (no per-render-pass pass to do it).
      if (m_workspace != nullptr) {
        m_workspace->syncViewPresentation(this);
        // layoutAttach only handles tiled arrivals.
        m_workspace->exitFullscreenForIncomingView(this);
      }
    }

    // Apply rule opacity: flush to scene buffers immediately so views on
    // inactive workspaces get the correct opacity when they become visible.
    if (rule.opacity) {
      m_ruleOpacity.snap(*rule.opacity);
      setFadeAlpha(m_fadeAlpha);
    }

    const bool launchPlacementUsed = m_launchPlacementPending
        && !launchRuleOverride
        && (assignedLaunchScratchpad
            || (!assignedScratchpad && m_workspace != nullptr && m_workspace->id() == m_launchWorkspaceId));
    Output* preferredOutput = m_server->outputFromWlr(m_server->preferredOutput());
    Workspace* preferredWorkspace = preferredOutput != nullptr && preferredOutput->workspaceGroup() != nullptr
        ? preferredOutput->workspaceGroup()->active()
        : nullptr;
    const bool launchPlacementSilent = launchPlacementUsed
        && (assignedLaunchScratchpad ? m_server->scratchpadManager()->activeOn(preferredOutput)
                    != m_server->scratchpadManager()->nameFor(this)
                                     : m_workspace != preferredWorkspace);
    if (m_launchPlacementPending) {
      clearLaunchPlacement(!launchPlacementUsed, !launchPlacementUsed);
    }

    updateForeignIdentity();
    updateForeignState();
    const std::optional<bool> deferredActivation = std::exchange(m_deferredActivationTrusted, std::nullopt);
    const bool activateOnMap = deferredActivation.has_value()
        && rule.focusOnActivate.value_or(*deferredActivation || config().general.focusOnActivate);
    // An independent float must not cover fullscreen merely by opening. Explicit focus rules and activation can
    // reveal it, while dialogs retain their normal parent-aware opening behavior.
    const View* previousFocus = m_workspace != nullptr ? m_workspace->focusedView() : nullptr;
    const bool protectsFullscreen = !assignedScratchpad
        && !m_pinned
        && !m_tiled
        && !openingParented()
        && !requestedFullscreen()
        && !scheduledFullscreen()
        && !rule.defaultFullscreen.value_or(false)
        && m_workspace != nullptr
        && ((previousFocus != nullptr && previousFocus->scheduledFullscreen()) || m_workspace->floatingLayerRaised());
    const bool focusOnMap = !utility
        && (activateOnMap
            || (!deferredActivation.value_or(false) && rule.defaultFocused.value_or(!protectsFullscreen)));
    // A parentless peer has no transient chain to make it visible alongside a single selected member.
    // Select it only when it would normally take focus, leaving background windows available for cycling.
    if (inheritedFromApp
        && !m_onActiveWorkspace
        && focusOnMap
        && !m_server->sessionLocked()
        && acceptsKeyboardFocus()) {
      ScratchpadManager* scratchpad = m_server->scratchpadManager();
      scratchpad->summon(scratchpad->nameFor(this), scratchpad->outputFor(this), this);
    }
    const bool hiddenScratchpad = assignedScratchpad && !m_onActiveWorkspace;
    bool warpOnMap = false;
    if (!m_server->sessionLocked() && focusOnMap && !hiddenScratchpad && !launchPlacementSilent) {
      if (m_tiled && m_workspace != nullptr) {
        m_workspace->deferFocusChrome();
      }
      m_server->focus().focusView(this, activateOnMap ? FocusReason::XdgActivation : FocusReason::Startup);
      Overview* overview = m_server->overview();
      warpOnMap = config().input.cursor.warpOnOpen && (overview == nullptr || !overview->active());
    } else if (deferredActivation.has_value()) {
      setUrgent(true);
    }

    // Opening state is compositor-owned. Clients may restore a saved maximized
    // flag during this transition; only an explicit window rule or an honored
    // restore overrides the layout's initial size. Tiled and stacking restores
    // follow client_maximize; a tile's rule-owned full-width column stays below the edges.
    const bool ruleMaximized = !openingParented() && rule.defaultMaximize && *rule.defaultMaximize;
    const bool restoredMaximized = config().general.honorRestoredMaximize && requestedMaximized();
    const bool restoreToEdges = restoredMaximized
        && m_workspace != nullptr
        && (m_tiled || m_workspace->layoutMode() == LayoutMode::Stacking)
        && m_workspace->layoutConfig().clientMaximize == ClientMaximize::Edges;
    if (placed && !assignedScratchpad && (ruleMaximized || (restoredMaximized && !restoreToEdges))) {
      setMaximized(true);
    }
    // `focusOnMap` is the reveal argument here and below: the strip follows focus, so an opener that does not take
    // focus must not scroll it away from the window that still holds focus.
    if (placed && !assignedScratchpad && restoreToEdges) {
      setMaximizedToEdges(true, true, focusOnMap);
    }

    // After default_maximize so maximize-to-edges wins the column, but before
    // fullscreen: setFullscreen leaves and restores the maximize-to-edges state.
    // These two also present a window that opens into a scratchpad.
    if (placed && rule.defaultMaximizeToEdges && *rule.defaultMaximizeToEdges) {
      setMaximizedToEdges(true, true, focusOnMap);
    }

    // Fullscreen after workspace + focus so the view lands in the right place.
    if (placed && rule.defaultFullscreen && *rule.defaultFullscreen) {
      setFullscreen(true, FullscreenExitLayout::Immediate, focusOnMap);
    } else if (
        placed && predictedInheritance && !assignedScratchpad && requestedFullscreen() && !scheduledFullscreen()
    ) {
      // A predicted scratchpad suppressed this request during configure. Honour it on the actual workspace.
      if (resolvedRules().windowedFullscreen.value_or(false)) {
        setWindowedFullscreen(true);
      } else {
        setFullscreen(true, FullscreenExitLayout::Immediate, focusOnMap);
      }
    }

    if (placed) {
      settleOpeningAloneState();
    }

    if (!utility && transientParent() != nullptr) {
      raiseToTop();
    }

    if (draggedToplevel) {
      setFadeAlpha(1.0F);
      m_fade.snap(1.0);
    } else if (m_onActiveWorkspace) {
      const auto& animation = config().animation;
      const auto& open = animation.windowsIn;
      const bool customShader = effectRegistry().animationEffect(AnimationEvent::WindowsIn) != nullptr;
      m_customFade = animation.enabled && open.enabled && customShader;
      const bool animates =
          animation.enabled && open.enabled && (open.style != WindowAnimationStyle::None || customShader);
      const bool tiledMember =
          m_tiled && !layoutFullscreen() && m_workspace != nullptr && m_workspace->layout().columnOf(this) >= 0;
      if (!animates) {
        setFadeAlpha(1.0F);
        m_fade.snap(1.0);
      } else if (tiledMember && (m_workspace->arrangePending() || tiledOpeningDeferred())) {
        // The admitting arrange places a tiled member and starts its windows_in in the final slot, alongside any
        // windows_move reflow that makes room for it. An overview card follows that same reveal. When no arrange is
        // pending, an arrange already ran during this map (a placement rule cancelled a startup fullscreen request)
        // and placed the view; hiding it now would wait for that arrange again.
        deferTiledOpening();
      } else {
        setFadeAlpha(0.0F);
        m_fade.snap(0.0);
        m_fade.retarget(1.0, open.durationMs, open.curve);

        // Fullscreen and floating windows apply the inset to the box they rest in on every fade tick: the output box
        // the arrange after this map assigns, or the float's position at the size its client draws by then.
        if (!m_customFade && (open.style == WindowAnimationStyle::Popin || open.style == WindowAnimationStyle::Zoom)) {
          m_openingScale = std::clamp(open.style == WindowAnimationStyle::Zoom ? 0.5 : open.scale, 0.0, 1.0);
        } else if (!m_customFade && open.style == WindowAnimationStyle::Slide) {
          m_openingSlide = kOpenSlidePx;
        }
        if (openingInsetPending() && layoutFullscreen()) {
          const wlr_box area = fullscreenLayoutBox();
          setLayoutTarget(area.x, area.y);
          presentBox(area);
        } else if (openingInsetPending() && !m_tiled) {
          presentBox(floatingOpeningBox());
        }
        scheduleFrame();
      }
    }

    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewMapped(this);
    }
    m_server->updateIdleInhibit();
    if (Output* output = currentOutput()) {
      output->updateHdr();
    }
    if (m_displacedHome) {
      // Snapshot peers retain their member ids while this view is unmapped.
      // Replay their shared structure now that this member is visible again.
      m_server->scheduleDisplacedViewRestore();
    }
    // A window that maps without focus takes its shade at once; focus changes before now found it unmapped.
    retargetFocusShade(false);
    // Opening rules resolve before default_floating and default_pinned move the window, so the state selectors may
    // pick a different set of dynamic effects than the ones applied above.
    applyDynamicRules();
    syncMinimizeEligibility();
    if (draggedToplevel) {
      m_server->seat()->toplevelDrags().mapped(this, restoreTiled && !assignedScratchpad);
    }
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      // A remap can retain membership in an empty workspace without going through addView().
      m_workspace->group()->reconcileDynamic();
    }
    // Qt can map its tools before the window that owns them.
    if (m_xsurface != nullptr) {
      wlr_xwayland_surface* child = nullptr;
      wl_list_for_each(child, &m_xsurface->children, parent_link) {
        if (View* view = fromSurface(child->surface); view != nullptr && view->mapped()) {
          view->reconcileAttachment();
        }
      }
    }
    // Warp once the map has placed the view: warping flushes the pending arrange. An attached dialog hands focus to its
    // placement root and does not warp, and a held button or drag keeps the pointer where the user has it.
    const wlr_seat* seat = m_server->seat()->wlr();
    if (warpOnMap
        && m_workspace != nullptr
        && m_workspace->focusedView() == this
        && m_server->cursor()->isPassthrough()
        && seat->drag == nullptr
        && seat->pointer_state.button_count == 0) {
      m_server->cursor()->warpToView(*this);
    }
  }

  void View::handleUnmap(bool animateClose) {
    // Resolve the pad before the attachment links below are released: an attached dialog reaches its pad through its
    // placement root, and `unlinkAttachment()` drops that link.
    Workspace* snapshotWorkspace = m_workspace;
    if (snapshotWorkspace == nullptr && m_server->scratchpadManager() != nullptr) {
      snapshotWorkspace = m_server->scratchpadManager()->workspaceFor(this);
    }
    m_server->seat()->toplevelDrags().unmapped(this);
    if (m_effectSelectionIdle != nullptr) {
      wl_event_source_remove(m_effectSelectionIdle);
      m_effectSelectionIdle = nullptr;
    }
    // Attachments leave before anything below hides or tears down this window's frame, which holds them.
    releaseAttachments();
    if (attached()) {
      const bool heldInput = View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface) == this;
      View* root = placementRoot();
      unlinkAttachment();
      if (heldInput) {
        m_server->focus().focusView(root, FocusReason::Directional);
      }
    }
    Workspace* closingWorkspace = m_workspace;
    Cursor* cursor = m_server->cursor();
    wlr_seat* seat = m_server->seat()->wlr();
    const Overview* overview = m_server->overview();
    View* pointerView = nullptr;
    if (cursor != nullptr) {
      wlr_surface* pointerSurface = nullptr;
      double pointerSx = 0.0;
      double pointerSy = 0.0;
      LayerSurface* pointerLayer = nullptr;
      pointerView = m_server->focus().viewAt(
          cursor->wlr()->x, cursor->wlr()->y, &pointerSurface, &pointerSx, &pointerSy, &pointerLayer
      );
      if (pointerLayer != nullptr) {
        pointerView = nullptr;
      }
    }
    const bool focusRevealedTile = closingWorkspace != nullptr
        && closingWorkspace->focusedView() == this
        && closingWorkspace->active()
        && m_tiled
        && !shellParentRequested()
        && config().input.focus.followsMouseEnabled()
        && !m_server->sessionLocked()
        && m_server->focus().exclusiveKeyboardLayer() == nullptr
        && (overview == nullptr || !overview->active())
        && cursor != nullptr
        && cursor->isPassthrough()
        && seat->drag == nullptr
        && seat->pointer_state.button_count == 0
        && View::fromSurface(seat->keyboard_state.focused_surface) == this
        && pointerView == this
        && wlr_box_contains_point(&m_presentedBox, cursor->wlr()->x, cursor->wlr()->y);
    const double closePointerX = cursor != nullptr ? cursor->wlr()->x : 0.0;
    const double closePointerY = cursor != nullptr ? cursor->wlr()->y : 0.0;
    // A pinned window stacks above a modal scratchpad and focusing it leaves the pad up. Closing it hands focus back
    // to the pad, not to the workspace behind it, which would dismiss the pad.
    ScratchpadManager* closingPad = m_server->scratchpadManager();
    Output* closingOutput = currentOutput();
    const bool focusBackToPad = m_pinned
        && closingPad != nullptr
        && !closingPad->contains(this)
        && closingPad->modalOn(closingOutput)
        && View::fromSurface(seat->keyboard_state.focused_surface) == this;

    setUrgent(false);
    m_floatingMaximized = false;
    m_remaximizeOnTile = false;
    m_maximizedToEdges = false;
    m_fullscreenRestoreBox.reset();
    clearRegionState();
    m_restorePinnedAfterFullscreen = false;
    m_xCompositorFullscreen = false;
    if (m_pinned) {
      m_pinned = false;
      m_restoreTiledAfterUnpin = false;
      if (m_workspace != nullptr) {
        setSceneParent(m_workspace->viewLayer(false));
        setOnActiveWorkspace(m_workspace->active());
      }
    }
    if (m_server->scratchpadManager() != nullptr) {
      m_server->scratchpadManager()->remove(this);
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewUnmapped(this, animateClose);
    }
    // Replacement focus can hide the closing tab. Capture while its current visibility still decides eligibility.
    const CloseSnapshotId snapshot = animateClose ? beginCloseAnimation(snapshotWorkspace) : kInvalidCloseSnapshot;
    // Where the live window stacks decides where its snapshot fades: a tile stays under the floating windows.
    const bool snapshotTiled =
        snapshotWorkspace != nullptr && m_sceneTree->node.parent == snapshotWorkspace->viewLayer(true);
    // After the close capture, so a minimized window closes unseen. The live node is not re-enabled: a remap shows the
    // window normally.
    if (m_minimized) {
      endMinimizeFade();
      m_minimized = false;
      if (m_foreign != nullptr) {
        wlr_foreign_toplevel_handle_v1_set_minimized(m_foreign, false);
      }
    }
    if (m_workspace != nullptr) {
      m_workspace->forgetShowDesktopFocus(this);
    }
    // A pad that cannot take the keyboard leaves it to the replacement below, as without the pad.
    const bool padTookFocus = focusBackToPad && closingPad->focusOn(closingOutput);
    // Choose the layout neighbor while this view still belongs to the layout. Waiting for destroy loses that position.
    // It remains the fallback when the pointer did not belong to the closing tile or no survivor takes its place.
    if (m_workspace != nullptr && m_workspace->focusedView() == this) {
      View* replacement = m_workspace->focusReplacementForRemoval(this);
      if (replacement != nullptr) {
        // The layout judges the pair once this column is gone, so the reveal this unblocks may only fit the survivor.
        m_workspace->noteRemovalOfFocusedColumn(m_workspace->layout().columnOf(this));
        if (m_tiled) {
          m_workspace->deferFocusChrome();
        }
        if (m_workspace->active()
            && View::fromSurface(seat->keyboard_state.focused_surface) == this
            && !m_server->sessionLocked()
            && !padTookFocus) {
          m_server->focus().focusView(replacement, m_tiled ? FocusReason::Directional : FocusReason::Refocus);
        } else {
          m_workspace->setFocusedView(replacement);
        }
      } else {
        m_workspace->setFocusedView(nullptr);
      }
    }
    // The closing snapshot must retain any in-flight opening shader first.
    wlr_scene_node_clear_animations(&m_contentTree->node);
    if (m_resizeCrossfadeSlotBound) {
      if (wlr_scene_node* surfaceNode = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
        wlr_scene_node_set_animation_output_clip(surfaceNode, nullptr);
        wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
      }
      m_resizeCrossfadeSlotBound = false;
      m_resizeCrossfadeTransitionId = 0;
      m_resizeCrossfadeStartMsec.reset();
    }
    m_heldSnapshotMasked = false;
    m_dragSlotBound = false;
    // The snapshot holds the frozen deformation; the live sheet ends here.
    m_dragPhysics = DragPhysics{};
    // Land the resting tree so a later remap cannot reappear unclipped under the
    // drag tree. homeTree() is authoritative: the states above are already stripped.
    const bool needsRehome =
        m_pendingHomeParent != nullptr || m_sceneTree->node.parent == m_server->sceneRoots().tree(SceneRoot::Drag);
    m_releaseRehomeArmed = false;
    m_pendingHomeParent = nullptr;
    if (needsRehome) {
      setSceneParent(homeTree());
    }
    // The window slots leave with the snapshot; a remap binds them again.
    if (m_effects.needsSurface()) {
      wlr_surface* surface = rootSurface();
      clearWindowEffectSlots(toplevelSurfaceTreeNode(m_contentTree, surface));
      if (m_captureScene != nullptr) {
        clearWindowEffectSlots(toplevelSurfaceTreeNode(&m_captureScene->tree, surface));
      }
    }
    cancelFadeAnimation();
    // The workspace owns the snapshot's visibility and its slide translation from here.
    if (snapshot != kInvalidCloseSnapshot && snapshotWorkspace != nullptr) {
      snapshotWorkspace->trackCloseSnapshot(snapshot, m_presentedBox, snapshotTiled);
    }
    cancelSizeAnimation();
    m_tiledSizeRequest.reset();
    m_layoutPresentationHeld = false;
    cancelPositionAnimation();
    m_effects.detach();
    m_ssdFrame.reset();
    m_decoration.setBordersEnabled(false);
    m_decoration.hideEffects();
    m_presentation.setBackdropEnabled(false);
    if (m_sceneTree != nullptr) {
      setNodeEnabled(false);
    }
    if (currentFullscreen() || scheduledFullscreen()) {
      // Move out of the fullscreen layer back to the normal workspace/xdg tree.
      setSceneParent(m_workspace ? m_workspace->viewLayer(m_tiled) : m_server->sceneRoots().tree(SceneRoot::Windows));
    }
    const bool hadRuntimeEffects = m_effects.slot(EffectKind::Border).runtimeSelector.has_value()
        || m_effects.slot(EffectKind::Window).runtimeSelector.has_value();
    m_mapped = false;
    // The close snapshot already carries the shade. Unfocusing on the way out may have started a fade.
    m_focusDim.snap(1.0);
    syncFocusShade();
    m_floatedByStackingLayout = false;
    if (m_workspace != nullptr) {
      m_workspace->syncFloatingStack(this);
    }
    m_effects.resetSlots();
    if (hadRuntimeEffects) {
      m_server->effects().prepare(m_server->renderer());
    }
    m_openingParentRequested = false;
    m_launchToken.reset();
    m_acceptClientMaximizeRequests = false;
    m_consumeRestoredMaximizeRequest = false;
    m_acceptClientMaximizeSerial.reset();
    if (m_acceptClientMaximizeIdle != nullptr) {
      wl_event_source_remove(m_acceptClientMaximizeIdle);
      m_acceptClientMaximizeIdle = nullptr;
    }
    m_server->updateIdleInhibit();
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      Output* output = m_workspace->group()->output();
      output->updateVrr();
      output->updateHdr();
    }
    m_server->scheduleIpcWindowsEvent();
    m_server->scheduleIpcWorkspacesEvent();
    m_positioned = false;
    m_presentedTiledBox = {};
    if (m_workspace != nullptr) {
      if (m_tiled) {
        m_workspace->holdCloseSnapshot(snapshot);
      }
      m_workspace->layoutDetach(this, m_tiled);
      if (focusRevealedTile) {
        // The scene may still be animating from its old geometry. Arrange now, then read the authoritative layout
        // targets once so compositor motion cannot produce a chain of hover focus changes.
        m_workspace->flushArrange();
        View* replacement = tiledViewAtLayoutPoint(*m_workspace, closePointerX, closePointerY);
        if (replacement != nullptr && m_workspace->focusedView() != replacement) {
          m_server->focus().focusView(replacement, FocusReason::PointerHover);
        }
      }
    }
    leaveForeignOutput();
    setForeignActivated(false);
    // The click pair outlives the grab machinery, so drop it here; the grab
    // reset below covers any deferred or promoted press.
    m_server->cursor()->forgetView(this);
    if (m_onActiveWorkspace) {
      m_server->cursor()->refocusAfterSceneChange();
    }
    // Detaching a browser's last tab can unmap the origin while a different
    // toplevel is being carried by that same data drag.
    const View* carried = m_server->cursor()->toplevelDragView();
    if (!m_server->cursor()->isPassthrough() && (carried == nullptr || carried == this)) {
      m_server->cursor()->resetMode();
    }
    m_initialTitleRulesSettled = false;
    m_initialContentTypeRulesSettled = false;
    m_initialRules = {};
    m_openingFloatingRuleSize = {};
    m_openingInheritedScratchpad = false;
    m_initialRuleHistory.clear();
    m_initialRuleState = {};
    m_initialRulesAppId.reset();
    m_initialRulesTitle.reset();
    m_initialRulesXdgTag.reset();
    m_initialRulesContentType = ContentType::None;
    m_namedScrollingColumnName.reset();
    m_namedScrollingColumnOrder.reset();
    m_ownsNamedScrollingColumnExtent = false;
    m_ruleOpacity.snap(1.0);
    m_ruleBlur.snap(0.0);
    m_outerBorderColorAnim.snap(m_outerBorderColorAnim.target());
    m_appliedRuleState = {};
    m_appliedRuleOutput = nullptr;
    // An unmapped window keeps no layout state. The detach released its alone effect when the column survives it.
    m_aloneEffectsActive = false;
    m_aloneAction = AloneAction::None;
    m_lastAloneDelta = {};
    m_aloneSavedWidthFrac.reset();
    m_aloneOpeningSeed = AloneSeed::None;
    m_maximizeRestoreBox.reset();
    clearFloatingSizeRequest();
    clearOpeningGeometry();
    if (m_windowedFullscreen && roleInitialized()) {
      sendClientFullscreen(false);
    }
    m_windowedFullscreen = false;
    m_windowedFullscreenExitSerial.reset();
    if (m_displacedHome) {
      m_server->scheduleDisplacedViewRestore();
    }
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      // A client can keep its unmapped toplevel alive. Reconcile after its workspace and scene cleanup is complete.
      m_workspace->group()->reconcileDynamic();
    }
  }

  void View::syncContentType(wlr_surface* committedSurface) {
    if (committedSurface != nullptr) {
      const auto committed = std::ranges::find_if(m_viewSurfaceWatches, [committedSurface](const auto& watch) {
        return watch->surface == committedSurface;
      });
      if (committed != m_viewSurfaceWatches.end()) {
        (*committed)->contentType = m_server->surfaceContentType(committedSurface);
      }
    }

    struct Context {
      const View* view;
      ContentType effective = ContentType::None;
    } context{this};
    wlr_surface_for_each_surface(
        rootSurface(),
        [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
          auto& context = *static_cast<Context*>(data);
          const auto watch = std::ranges::find_if(context.view->m_viewSurfaceWatches, [surface](const auto& candidate) {
            return candidate->surface == surface;
          });
          if (watch == context.view->m_viewSurfaceWatches.end()) {
            return;
          }

          if (contentTypePriority((*watch)->contentType) > contentTypePriority(context.effective)) {
            context.effective = (*watch)->contentType;
          }
        },
        &context
    );
    const ContentType next = context.effective;
    if (next == m_contentType) {
      return;
    }
    m_contentType = next;
    m_server->scheduleIpcWindowsEvent();
    if (m_mapped) {
      if (!m_initialContentTypeRulesSettled && next != ContentType::None) {
        m_initialContentTypeRulesSettled = true;
        m_initialRulesContentType = next;
        applyWindowRules();
        return;
      }
      applyDynamicRules();
    }
  }

  void View::syncCaptureClip() {
    if (m_captureScene == nullptr) {
      return;
    }
    // Same bounds as on-screen presentation, so a stale window geometry does not crop the capture. Client subsurfaces
    // stay visible and buffer content outside the window is excluded; window-owned popups are separate children.
    const wlr_box captureClip = committedContentBox();
    wlr_scene_subsurface_tree_set_clip(&m_captureScene->tree.node, &captureClip);
    for (const auto& capture : m_captureSources) {
      if (!capture->revoked) {
        umbrielfx_scene_capture_source_refresh(capture->source);
      }
    }
  }

  void View::handleCommit(bool reconfigureOpeningState) {
    UMBRIEL_ZONE("View::handleCommit");
    if (m_windowedFullscreenExitSerial && configureSettled(*m_windowedFullscreenExitSerial)) {
      m_windowedFullscreenExitSerial.reset();
    }
    // Client transparency can change on any commit. An unmap commit reaches here after handleUnmap hid the backdrop.
    if (m_mapped) {
      m_presentation.setFullscreenOpaque(fullscreenOpaque());
    }
    syncCaptureClip();
    syncXwaylandShape();
    if (openingConfigurePending() || reconfigureOpeningState) {
      m_openingFloatingRuleSize = {};
      // Resolve window rules early to influence initial tiled/float decision and size.
      WindowRuleState openingState = ruleState();
      openingState.focused = false;
      openingState.floating = !looksTiled();
      openingState.alone = false;
      // Predict the pad for the first buffer, then check focus again at map without retaining a view pointer.
      const View* scratchpadSource = focusedScratchpadSource();
      ResolvedWindowRule rule = resolveRulesForOpening(openingState, scratchpadSource);
      syncXdgDecorationMode(rule.titleBar.value_or(config().appearance.titleBar.mode));
      if (m_launchFloating && !rule.defaultFloating) {
        rule.defaultFloating = true;
      }
      ScratchpadManager* scratchpadManager = m_server->scratchpadManager();
      const bool launchRuleOverride = m_launchPlacementPending
          && (rule.defaultOutput.has_value()
              || rule.defaultWorkspace.has_value()
              || rule.defaultScratchpad.has_value());
      m_openingInheritedScratchpad = scratchpadSource != nullptr && allowsScratchpadInheritance(rule);
      const std::string_view openingScratchpad = openingScratchpadName(rule, scratchpadSource);
      const bool openingInScratchpad = !openingScratchpad.empty()
          && scratchpadManager != nullptr
          && scratchpadManager->hasScratchpad(openingScratchpad);
      // A pad that has never had an output has no workspace yet, so its window opens floating until the pad arranges
      // it.
      Workspace* openingPadWorkspace =
          openingInScratchpad ? scratchpadManager->workspaceOf(openingScratchpad) : nullptr;
      const bool passiveUtility = passiveXwaylandUtility();
      bool wantTiled = !m_server->seat()->toplevelDrags().attached(m_toplevel)
          && !passiveUtility
          && (!openingInScratchpad || openingPadWorkspace != nullptr)
          && !rule.defaultPinned.value_or(false)
          && (rule.defaultFloating ? !*rule.defaultFloating : looksTiled());
      if (passiveUtility) {
        // The opening configure carries the frame's position, so start it where the client put the window.
        const XwaylandRegion region = m_server->xwayland()->outputs().regionAtX(m_xsurface->x, m_xsurface->y);
        setPosition(region.toLayoutX(m_xsurface->x), region.toLayoutY(m_xsurface->y));
      }

      // Resolve the workspace this view will attach to, so the output and layout that will actually arrange it are the
      // ones that size the first configure.
      Workspace* launchWorkspace = m_launchWorkspace != nullptr ? m_launchWorkspace->workspace : nullptr;
      Workspace* target = openingPadWorkspace != nullptr
          ? openingPadWorkspace
          : (launchRuleOverride ? nullptr : (m_workspace != nullptr ? m_workspace : launchWorkspace));
      Output* preferred = preferredOpeningOutput(rule);
      WorkspaceGroup* targetGroup = target != nullptr
          ? target->group()
          : windowRuleWorkspaceGroup(*m_server, rule, preferred != nullptr ? preferred->workspaceGroup() : nullptr);
      if (target == nullptr) {
        target = windowRuleWorkspace(targetGroup, rule);
      }

      const bool layoutFloats =
          (target != nullptr ? target->layoutMode() : resolveGlobalLayout(config()).mode) == LayoutMode::Stacking;
      wantTiled = wantTiled && !layoutFloats;

      // A window that opens in the only tiled column is configured in its `match.is_alone` state right away, instead
      // of showing one frame at the size its not-alone rules give it. Alone-ness depends on the workspace those rules
      // select, so this is a second pass, and it overrides only the settings the alone effect owns. Fullscreen and
      // maximize-to-edges still need this window to be the only tile in that column. A state that neither the client
      // nor the not-alone rules asked for is recorded as the alone rules' own, for map to hand to that effect.
      const bool openingSoleTiled = target == nullptr || target->isOnlyTiledView(this);
      ResolvedWindowRule alone = resolveRulesWithAlone(true, predictedRuleOutput(rule, scratchpadSource));
      const bool openingAlone = wantTiled
          && (target == nullptr
              || target->wouldBeAloneInLayout(
                  this, alone.defaultScrollingColumn.value_or(""), alone.defaultScrollingColumnOrder
              ));
      if (openingAlone) {
        if (!openingSoleTiled) {
          alone.defaultFullscreen.reset();
          alone.defaultMaximizeToEdges.reset();
        }
        const bool seedFullscreen = alone.defaultFullscreen.value_or(false) && !rule.defaultFullscreen.value_or(false);
        const bool seedMaximizeToEdges =
            alone.defaultMaximizeToEdges.value_or(false) && !rule.defaultMaximizeToEdges.value_or(false);
        const bool seedMaximized =
            (alone.defaultMaximize.value_or(false) && !openingParented() && !rule.defaultMaximize.value_or(false))
            || seedMaximizeToEdges;
        // A client's restored maximize flag only blocks alone ownership when we honor it. Otherwise alone seeds as
        // usual and the restore is ignored (and consumed after map if the client re-asserts it).
        const bool clientOwnsRestoredMaximize = config().general.honorRestoredMaximize && requestedMaximized();
        if (seedFullscreen && !requestedFullscreen()) {
          m_aloneOpeningSeed = AloneSeed::Fullscreen;
        } else if (seedMaximized && !requestedFullscreen() && !clientOwnsRestoredMaximize) {
          m_aloneOpeningSeed = seedMaximizeToEdges ? AloneSeed::MaximizeToEdges : AloneSeed::Maximize;
        }
        if (openingSoleTiled) {
          rule.defaultFullscreen = alone.defaultFullscreen;
          rule.defaultMaximizeToEdges = alone.defaultMaximizeToEdges;
        }
        rule.defaultMaximize = alone.defaultMaximize;
        rule.defaultScrollingExtentPx = alone.defaultScrollingExtentPx;
        rule.defaultScrollingExtent = alone.defaultScrollingExtent;
        rule.defaultScrollingColumn = alone.defaultScrollingColumn;
        rule.defaultScrollingColumnOrder = alone.defaultScrollingColumnOrder;
      }

      const bool clientFullscreen = !openingInScratchpad && requestedFullscreen();
      bool wantWindowedFullscreen = false;
      if (clientFullscreen && !rule.defaultFullscreen.value_or(false)) {
        // The request policy sees the opening placement before m_tiled and layout membership are committed.
        openingState.floating = !wantTiled;
        openingState.alone = openingAlone;
        wantWindowedFullscreen =
            resolveRulesForOpening(openingState, scratchpadSource).windowedFullscreen.value_or(false);
      }
      const bool wantFullscreen =
          (clientFullscreen && !wantWindowedFullscreen) || rule.defaultFullscreen.value_or(false);
      const bool layoutMaximizeToEdges =
          (target != nullptr ? target->layoutConfig().clientMaximize : config().layout.clientMaximize)
          == ClientMaximize::Edges;
      // Dwindle and Master refuse a maximize to a tile opening without focus over the focused tile, so its first
      // configure must not ask for one.
      const bool coverRefused =
          wantTiled && target != nullptr && !rule.defaultFocused.value_or(true) && target->refusesUnfocusedCover();
      const bool wantMaximizeToEdges = !coverRefused
          && (openingInScratchpad ? !wantFullscreen && rule.defaultMaximizeToEdges && *rule.defaultMaximizeToEdges
                                  : (rule.defaultMaximizeToEdges && *rule.defaultMaximizeToEdges)
                      || (config().general.honorRestoredMaximize && requestedMaximized() && layoutMaximizeToEdges));
      const bool wantMaximized = !coverRefused
          && (openingInScratchpad ? wantMaximizeToEdges
                                  : (!openingParented() && rule.defaultMaximize && *rule.defaultMaximize)
                      || wantMaximizeToEdges
                      || (config().general.honorRestoredMaximize && requestedMaximized()));

      Output* targetOutput = targetGroup != nullptr ? targetGroup->output() : preferred;
      if (openingInScratchpad) {
        targetOutput = scratchpadManager->presentationOutput(openingScratchpad, targetOutput);
      }

      // Before map the view can still resolve to another output. Tell the client the scale of the output it opens on
      // before its first configure: Wine converts its pixel size with that scale, and a correction after map leaves the
      // window larger than its content. A dialog that will attach opens on its parent's output instead
      // (output/opening_scale).
      const View* attachParent = wantsAttach() ? shellParent() : nullptr;
      Output* scaleOutput = attachParent != nullptr ? attachParent->currentOutput() : targetOutput;
      if (scaleOutput != nullptr) {
        forEachSurface(&Output::notifySurfaceScaleIter, scaleOutput);
      }

      // With prefer_no_csd, floating windows are told they are tiled too, so client decorations drop the rounded
      // corners and shadows the border cannot follow.
      const bool tiledEdges = wantTiled || config().appearance.preferNoCsd;
      setTiledState(tiledEdges ? WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT : 0);
      if (wantWindowedFullscreen) {
        setWindowedFullscreen(true);
      }

      if (wantFullscreen) {
        if (reconfigureOpeningState && m_toplevel != nullptr) {
          // A late XDG request must save the pending floating size before replacing it with the output size.
          setFullscreen(true);
        } else {
          // An X11 request before the first buffer is too early to configure; the role preserves it until map.
          setFullscreenState(true);
        }
        wlr_box fullArea{};
        wlr_output* initialOutput = targetOutput != nullptr ? targetOutput->wlr() : m_server->preferredOutput();
        if (initialOutput != nullptr) {
          wlr_output_layout_get_box(m_server->outputLayout(), initialOutput, &fullArea);
        }
        if (fullArea.width > 0 && fullArea.height > 0) {
          configureSize(fullArea.width, fullArea.height);
        }
      } else if (wantTiled) {
        const wlr_box usable = openingUsableArea(targetOutput);

        // No workspace yet (no output, or none active): fall back to a throwaway layout built from the global config,
        // so the sizing rule stays the layout's either way.
        const ResolvedLayoutConfig globalConfig =
            target != nullptr ? ResolvedLayoutConfig{} : resolveGlobalLayout(config());
        std::unique_ptr<Layout> fallbackLayout;
        if (target == nullptr) {
          fallbackLayout = createLayout(globalConfig.mode);
          fallbackLayout->setConfig(&globalConfig);
        }
        const Layout& layout = target != nullptr ? target->layout() : *fallbackLayout;
        const wlr_box tiledArea =
            target != nullptr ? target->tiledArea() : applyLayoutStruts(usable, globalConfig.struts);

        Layout::InitialSize initial;
        const std::optional<Layout::InitialSize> namedScrollingColumnInitial =
            target != nullptr && rule.defaultScrollingColumn
            ? target->initialNamedScrollingColumnSize(
                  this, tiledArea, *rule.defaultScrollingColumn, rule.defaultScrollingColumnOrder, wantMaximized
              )
            : std::nullopt;
        if (wantMaximizeToEdges) {
          initial = {.width = usable.width, .height = usable.height};
        } else if (namedScrollingColumnInitial) {
          initial = *namedScrollingColumnInitial;
        } else if (wantMaximized && target != nullptr) {
          initial = target->initialMaximizedSize(this, tiledArea);
        } else {
          initial = layout.initialSize(
              tiledArea, wantMaximized, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx,
              target != nullptr ? target->focusedView() : nullptr
          );
        }
        const ResolvedLayoutConfig& openingLayout = target != nullptr ? target->layoutConfig() : globalConfig;
        const bool opensTabbed = openingLayout.tabs.defaultDisplay == ColumnDisplay::Tabbed
            || rule.defaultColumnDisplay.value_or(ColumnDisplay::Normal) == ColumnDisplay::Tabbed;
        if (!wantMaximizeToEdges
            && wantsTitleBar(rule.titleBar.value_or(config().appearance.titleBar.mode))
            && !opensTabbed) {
          initial.height =
              std::max(1, initial.height - rule.titleBarHeight.value_or(config().appearance.titleBar.height));
        }
        const SizeHints hints = sizeHints();
        const int width =
            (initial.width > 0 && !wantMaximizeToEdges) ? clampWidth(initial.width, hints) : initial.width;
        const int height =
            (initial.height > 0 && !wantMaximizeToEdges) ? clampHeight(initial.height, hints) : initial.height;
        configureSize(width, height);
        if (wantMaximized) {
          setMaximizedState(true);
        }
        rememberOpeningGeometry(rule, true);
      } else {
        if (wantMaximized) {
          const int barHeight = wantsTitleBar(rule.titleBar.value_or(config().appearance.titleBar.mode))
              ? rule.titleBarHeight.value_or(config().appearance.titleBar.height)
              : 0;
          const wlr_box box = floatingMaximizedBox(
              openingUsableArea(targetOutput), wantMaximizeToEdges, barHeight,
              target != nullptr ? &target->layoutConfig() : nullptr
          );
          requestFloatingSize(box.width, box.height);
          setMaximizedState(true);
        } else {
          const wlr_box usable = openingUsableArea(targetOutput);
          m_openingFloatingRuleSize = floatingRuleSize(rule, usable);
          requestFloatingSize(m_openingFloatingRuleSize[0], m_openingFloatingRuleSize[1]);
        }
        rememberOpeningGeometry(rule, false);
      }
    }
    commitFloatingSize();
    (void)settleTiledSizeRequest();
    if (m_mapped && m_workspace != nullptr) {
      m_workspace->releaseAnsweredLayoutHold();
    }
    applyCornerRadius();
    // Re-apply the owner's frame and clip after each client commit. A tiled commit is not a resize request: Chromium
    // can change its geometry without changing configure, but the layout still owns its box.
    if (m_mapped && m_tiled && m_workspace != nullptr && m_workspace->active()) {
      m_workspace->syncViewPresentation(this);
    } else if (m_mapped && !m_tiled) {
      if (scheduledFullscreen() && m_onActiveWorkspace) {
        // Keep fullscreen placement authoritative; the xdg scene helper just
        // reset the surface offset for this commit.
        applyFullscreenLayout();
      } else {
        syncFloatingResizePosition();
        adoptFloatingClientSize();
        // Enable + clip through the current presentation owner.
        syncOwnedPresentation();
      }
    } else {
      updateBlur();
      updateShadow();
    }
    updateForeignState();
    if (Output* output = currentOutput()) {
      // An output counts a view as fullscreen until its client commits the exit, so that commit changes the VRR policy.
      if (m_committedFullscreen != currentFullscreen()) {
        output->updateVrr();
      }
      output->updateHdr();
    }
    // The commit that leaves fullscreen uncovers top-layer surfaces, so an exclusive one takes the seat back.
    if (m_committedFullscreen && !currentFullscreen() && m_mapped) {
      if (LayerSurface* layer = m_server->focus().exclusiveKeyboardLayer()) {
        layer->focus();
      }
    }
    m_committedFullscreen = currentFullscreen();
    if (m_mapped && m_acceptClientMaximizeSerial && configureSettled(*m_acceptClientMaximizeSerial)) {
      m_acceptClientMaximizeSerial.reset();
      m_acceptClientMaximizeRequests = true;
    }
    // The first root commit after the opening gate settles the restore sequence.
    // A later maximize request is client intent and must not be consumed.
    if (m_mapped && m_acceptClientMaximizeRequests) {
      m_consumeRestoredMaximizeRequest = false;
    }
    // Parent trees can move the window without a setScenePosition; keep the X server's idea of it current.
    if (m_mapped && m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
    const wlr_box content = committedContentBox();
    if (content.width != m_ipcContentSize.width || content.height != m_ipcContentSize.height) {
      m_ipcContentSize = {.width = content.width, .height = content.height};
      if (m_mapped) {
        m_server->scheduleIpcWindowsEvent();
      }
    }
    if (Ipc* ipc = m_server->ipc()) {
      ipc->notifyWindowCommitted();
    }
  }

  void View::roleDestroyed() {
    cancelFadeAnimation();
    cancelPositionAnimation();
    leaveForeignOutput();
    if (m_foreign != nullptr) {
      wl_list_remove(&m_foreignActivate.link);
      wl_list_remove(&m_foreignClose.link);
      wl_list_remove(&m_foreignMinimize.link);
      wl_list_remove(&m_foreignDestroy.link);
      wlr_foreign_toplevel_handle_v1_destroy(m_foreign);
      m_foreign = nullptr;
    }
    if (m_extForeign != nullptr) {
      wl_list_remove(&m_extForeignDestroy.link);
      wlr_ext_foreign_toplevel_handle_v1_destroy(m_extForeign);
      m_extForeign = nullptr;
    }
    clearCaptureSources();

    clearViewSurfaceWatches();

    for (wl_listener* listener :
         {&m_map, &m_unmap, &m_commit, &m_configure, &m_destroy, &m_requestMove, &m_requestResize, &m_requestMaximize,
          &m_requestMinimize, &m_requestFullscreen, &m_setParent, &m_setTitle, &m_setAppId, &m_xRequestConfigure,
          &m_xRequestActivate, &m_xSetHints, &m_xShapeChanged, &m_xSetIcon, &m_setDecorations}) {
      removeListener(*listener);
    }
    m_sceneTree->node.data = nullptr;
    m_contentTree->node.data = nullptr;
    if (m_toplevel != nullptr) {
      m_toplevel->base->data = nullptr;
    } else {
      m_xsurface->data = nullptr;
    }
    m_server->removeView(this);
  }
} // namespace umbriel
