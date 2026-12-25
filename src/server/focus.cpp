#include "server/focus.h"

#include "config/config.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/node.h"
#include "scene/ssd_frame.h"
#include "server/keyboards.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("focus");

    constexpr std::string_view focusReasonName(FocusReason reason) {
      switch (reason) {
      case FocusReason::Directional:
        return "directional";
      case FocusReason::MinimizeHandoff:
        return "minimize-handoff";
      case FocusReason::PointerPress:
        return "pointer-press";
      case FocusReason::PointerHover:
        return "pointer-hover";
      case FocusReason::PointerScene:
        return "pointer-scene";
      case FocusReason::Grab:
        return "grab";
      case FocusReason::DragDrop:
        return "drag-drop";
      case FocusReason::Gesture:
        return "gesture";
      case FocusReason::Startup:
        return "startup";
      case FocusReason::Refocus:
        return "refocus";
      case FocusReason::XdgActivation:
        return "xdg-activation";
      case FocusReason::ForeignActivation:
        return "foreign-activation";
      }
      return "unknown";
    }
  } // namespace

  void FocusManager::focusView(View* view, FocusReason reason) {
    if (view == nullptr || m_server.sessionLocked()) {
      return;
    }
    // Workspace, MRU and reveal follow the placement root. The actual target decides who takes the keyboard.
    View* seatTarget = view->inputDelegate();
    view = view->placementRoot();

    if (!seatTarget->acceptsKeyboardFocus()) {
      return;
    }
    // PointerHover gate: reject focus entirely when revealing would exceed the configured max scroll fraction. Must run
    // before any side effects (MRU, seat focus) so an over-limit hover focuses nothing.
    if (reason == FocusReason::PointerHover && view->tiled()) {
      if (Workspace* workspace = view->workspace()) {
        const auto& maxScroll = config().input.focus.followsMouseMaxScroll;
        if (maxScroll && workspace->scrollFractionToReveal(view) > *maxScroll) {
          return;
        }
      }
    }

    cancelHoverRaise();

    // Focusing a window shows it.
    if (view->minimized()) {
      view->setMinimized(false);
    }

    if (Workspace* workspace = view->workspace()) {
      if (WorkspaceGroup* group = workspace->group(); group != nullptr && !view->pinned() && !workspace->active()) {
        const char* appId = view->appId() != nullptr ? view->appId() : "";
        // A group without a live output still has to activate; only the log's output name degrades.
        const Output* output = group->output();
        const char* outputName = output != nullptr && output->wlr() != nullptr ? output->wlr()->name : "<none>";
        const std::string_view current =
            group->active() != nullptr ? std::string_view(group->active()->name()) : std::string_view("<none>");
        kLog.debug(
            "workspace switch trigger=focus reason={} app_id='{}' output='{}' from='{}' to='{}'",
            focusReasonName(reason), appId, outputName, current, workspace->name()
        );
        // Switching away takes a scratchpad shown over the workspace with it, as a workspace switch does.
        if (ScratchpadManager* pad = m_server.scratchpadManager(); pad != nullptr && !pad->stickyOn(group->output())) {
          pad->dismissOn(group->output());
        }
        group->activate(workspace);
      }
    }
    if (!view->onActiveWorkspace() && !view->pinned()) {
      return;
    }
    if (m_server.scratchpadManager() != nullptr) {
      m_server.scratchpadManager()->noteFocus(view);
    }

    View* previous = View::fromSurface(m_server.seat()->wlr()->keyboard_state.focused_surface);
    // Read the rule before changing activation: a match.is_focused rule stops matching as soon as focus moves.
    const bool leavingConfinement = previous != nullptr && previous != seatTarget && previous->confinePointer();
    m_server.registry().promote(view);
    view->setUrgent(false);

    if (reason == FocusReason::XdgActivation || reason == FocusReason::ForeignActivation) {
      view->applyDeferredUnfullscreen();
    }
    // IPC or a taskbar picking a tile under a fullscreen tile shows it. Mapping, refocus, and application activation
    // leave the fullscreen alone.
    if (Workspace* workspace = view->workspace(); workspace != nullptr && reason == FocusReason::ForeignActivation) {
      workspace->endFullscreenOver(*view);
    }

    // Hover can focus without raising, or defer the raise until the pointer dwells. Refocus has its own raise policy.
    const bool followsPointer = reason == FocusReason::PointerHover || reason == FocusReason::PointerScene;
    const auto& focus = config().input.focus;
    const bool delayedRaise = followsPointer && focus.hoverRaises && focus.hoverRaiseDelayMs > 0;
    const bool raise = followsPointer    ? focus.hoverRaises && !delayedRaise
        : reason == FocusReason::Refocus ? focus.refocusRaises
                                         : reason != FocusReason::MinimizeHandoff;
    m_lastRaise = raise;
    // A focus choice made after a scene change outranks the pending refocus of the window under the pointer.
    if (reason != FocusReason::PointerScene) {
      m_server.cursor()->cancelSceneRefocus();
    }
    // Keep workspace focus while exclusive layer-shell holds the seat; refocus applies it later. focus() also returns
    // the seat to a layer that was uncovered by a fullscreen window leaving, and clears the previous window's
    // activation chrome. Overview owns the seat the same way, but keeps the chrome so card borders track the focused
    // window; the keyboard enter replays when it closes.
    const bool overviewActive = m_server.overview() != nullptr && m_server.overview()->active();
    if (LayerSurface* layer = exclusiveKeyboardLayer()) {
      layer->focus();
      // The workspace focus set below reaches the keyboard only through the pointer output's workspace, so remember
      // the choice for refocus() when the layer releases the seat.
      m_deferredView = view;
      m_deferredReason = reason;
    } else {
      m_deferredView = nullptr;
      seatTarget->applySeatFocus(!overviewActive, raise);
    }
    Workspace* workspace = view->workspace();
    if (workspace != nullptr && (!view->pinned() || workspace->active())) {
      workspace->setFocusedView(view, raise, !followsPointer);
    }
    if (delayedRaise && !overviewActive && m_deferredView == nullptr) {
      m_hoverRaiseView = view;
      armHoverRaise();
    }
    m_server.refreshOutputPolicies();
    if (overviewActive) {
      m_server.overview()->onFocusChanged();
    }
    // Pointer presses, compositor grabs, and completed gestures already align focus with their target. Keyboard and
    // activation-driven focus can instead replace the scene beneath a stationary pointer, so let the next eligible
    // hover refresh it once.
    if (!followsPointer
        && reason != FocusReason::PointerPress
        && reason != FocusReason::Grab
        && reason != FocusReason::DragDrop
        && reason != FocusReason::Gesture) {
      if (leavingConfinement) {
        m_server.cursor()->releaseRuleConfinement(*previous);
      } else {
        m_server.cursor()->invalidateHoverFocus();
      }
    }

    // Derive reveal policy from the focus reason.
    if (workspace == nullptr || !view->tiled()) {
      return;
    }
    switch (reason) {
    case FocusReason::Directional:
    case FocusReason::MinimizeHandoff:
    case FocusReason::PointerPress:
    case FocusReason::PointerHover:
    case FocusReason::DragDrop:
    case FocusReason::Startup:
    case FocusReason::Refocus:
    case FocusReason::XdgActivation:
    case FocusReason::ForeignActivation:
      workspace->activateFocusedColumn();
      workspace->markArrange(true);
      break;
    case FocusReason::Grab:
      // No reveal: the grab is about to move/detach the tile; revealing would
      // shift computed grab offsets and cause a visual jump.
      break;
    case FocusReason::Gesture:
      // No reveal: the finger already chose where the strip rests, and a reveal
      // would drag it somewhere else on release.
      break;
    case FocusReason::PointerScene:
      // No reveal: scrolling the strip would put another window under the stationary pointer and focus that one next.
      break;
    }
  }

  void FocusManager::armHoverRaise() {
    if (m_hoverRaiseTimer != nullptr) {
      return;
    }
    m_hoverRaiseTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_server.display()), onHoverRaiseTimer, this);
    if (m_hoverRaiseTimer != nullptr
        && wl_event_source_timer_update(m_hoverRaiseTimer, config().input.focus.hoverRaiseDelayMs) < 0) {
      disarmHoverRaise();
    }
  }

  void FocusManager::disarmHoverRaise() {
    if (m_hoverRaiseTimer != nullptr) {
      wl_event_source_remove(m_hoverRaiseTimer);
      m_hoverRaiseTimer = nullptr;
    }
  }

  void FocusManager::cancelHoverRaise() {
    disarmHoverRaise();
    m_hoverRaiseView = nullptr;
  }

  void FocusManager::notePointerHover(View* view, bool entered) {
    if (m_hoverRaiseView == nullptr) {
      return;
    }
    if (view == nullptr || view->placementRoot() != m_hoverRaiseView) {
      disarmHoverRaise();
    } else if (entered) {
      armHoverRaise();
    }
  }

  int FocusManager::onHoverRaiseTimer(void* data) {
    static_cast<FocusManager*>(data)->applyHoverRaise();
    return 0;
  }

  void FocusManager::applyHoverRaise() {
    disarmHoverRaise();
    View* view = m_hoverRaiseView;
    const auto& focus = config().input.focus;
    if (view == nullptr
        || !focus.followsMouseEnabled()
        || !focus.hoverRaises
        || focus.hoverRaiseDelayMs == 0
        || !view->mapped()
        || view->minimized()) {
      cancelHoverRaise();
      return;
    }
    View* hovered = m_server.cursor()->hoverRaiseTarget();
    if (hovered == nullptr || hovered->placementRoot() != view) {
      return;
    }
    View* seatTarget = hovered->inputDelegate();
    if (seatFocusedWindow(m_server) != seatTarget || !seatTarget->activated() || !seatTarget->acceptsKeyboardFocus()) {
      return;
    }

    // Raise the already focused window without replaying keyboard focus, MRU promotion or layout reveal.
    cancelHoverRaise();
    m_lastRaise = true;
    seatTarget->raiseToTop();
    if (Workspace* workspace = view->workspace(); workspace != nullptr && (!view->pinned() || workspace->active())) {
      workspace->setFocusedView(view, true, false);
    }
    m_server.refreshOutputPolicies();
  }

  void FocusManager::xwaylandHintsChanged(View* view) {
    if (view->mapped()
        && !view->acceptsKeyboardFocus()
        && view->rootSurface() != nullptr
        && m_server.seat()->wlr()->keyboard_state.focused_surface == view->rootSurface()) {
      clearKeyboardFocus();
      refocus();
    }
  }

  void FocusManager::restoreActivatedViewKeyboardFocus() {
    if (m_server.sessionLocked() || exclusiveKeyboardLayer() != nullptr) {
      return;
    }
    // A pointer drag clears normal pointer focus even when keyboard focus returns to the same activated view. The
    // synthetic motion after release must still get one chance to select the drop target under the cursor.
    m_server.cursor()->invalidateHoverFocus();
    View* seatFocused = View::fromSurface(m_server.seat()->wlr()->keyboard_state.focused_surface);
    for (const auto& entry : m_server.registry().all()) {
      if (entry->mapped() && entry->activated() && (entry->onActiveWorkspace() || entry->pinned())) {
        if (entry.get() == seatFocused) {
          return;
        }
        focusView(entry.get(), FocusReason::DragDrop);
        return;
      }
    }
  }

  LayerSurface* FocusManager::exclusiveKeyboardLayer() const {
    for (const auto& entry : m_server.layerSurfaces()) {
      if (entry->exclusiveKeyboard()) {
        return entry.get();
      }
    }
    return nullptr;
  }

  void FocusManager::refreshLayerFocus(Output* output) {
    if (m_server.sessionLocked() || (m_server.overview() != nullptr && m_server.overview()->active())) {
      return;
    }
    LayerSurface* focused = LayerSurface::fromSurface(m_server.seat()->wlr()->keyboard_state.focused_surface);
    if (focused != nullptr && focused->exclusiveKeyboard()) {
      return;
    }
    if (LayerSurface* exclusive = exclusiveKeyboardLayer()) {
      exclusive->focus();
      return;
    }
    if (focused == nullptr || focused->output() != output || focused->acceptsKeyboard()) {
      return;
    }
    if (ScratchpadManager* pad = m_server.scratchpadManager();
        pad != nullptr && pad->modalOn(output) && pad->focusOn(output)) {
      return;
    }
    Workspace* workspace = output->workspaceGroup() != nullptr ? output->workspaceGroup()->active() : nullptr;
    View* target = workspace != nullptr ? workspace->focusedView() : nullptr;
    if (target != nullptr
        && target->mapped()
        && !target->minimized()
        && target->inputDelegate()->acceptsKeyboardFocus()) {
      // The pan already placed the viewport; returning the seat must not reveal the remembered column.
      focusView(target, FocusReason::Gesture);
    } else {
      clearKeyboardFocus();
    }
  }

  bool FocusManager::retainCurrentKeyboardFocus() {
    if (m_server.overview() != nullptr && m_server.overview()->active()) {
      return false;
    }

    wlr_surface* focusedSurface = m_server.seat()->wlr()->keyboard_state.focused_surface;
    if (focusedSurface == nullptr || !focusedSurface->mapped) {
      return false;
    }

    const auto outputIsUsable = [this](Output* output) {
      return output != nullptr
          && output->wlr()->enabled
          && wlr_output_layout_get(m_server.outputLayout(), output->wlr()) != nullptr;
    };

    if (View* view = View::fromSurface(focusedSurface)) {
      // A window with a dialog attached hands the keyboard to the dialog instead of keeping it.
      if (!view->mapped()
          || !view->acceptsKeyboardFocus()
          || view->blocked()
          || (view->attachedUtility() && (!view->presented() || view->placementRoot()->layoutCovered()))
          || view->placementRoot()->minimized()
          || (!view->onActiveWorkspace() && !view->pinned())) {
        return false;
      }

      Output* output = nullptr;
      if (ScratchpadManager* scratchpad = m_server.scratchpadManager();
          scratchpad != nullptr && scratchpad->contains(view)) {
        output = scratchpad->outputFor(view);
      } else if (Workspace* workspace = view->workspace(); workspace != nullptr && workspace->group() != nullptr) {
        output = workspace->group()->output();
      } else if (view->pinned()) {
        output = view->currentOutput();
      }
      if (!outputIsUsable(output)) {
        return false;
      }

      // The seat surface is already correct. Refresh only the owner's chrome
      // and stacking so a popup or input grab keeps the exact focused surface.
      view->applySeatFocus(false, m_lastRaise);
      if (Workspace* workspace = view->workspace(); workspace != nullptr && (!view->pinned() || workspace->active())) {
        workspace->setFocusedView(view->placementRoot(), m_lastRaise, false);
      }
      m_server.refreshOutputPolicies();
      return true;
    }

    if (LayerSurface* layer = LayerSurface::fromSurface(focusedSurface);
        layer != nullptr && layer->acceptsKeyboard() && outputIsUsable(layer->output())) {
      // Preserve an on-demand layer and any popup grab it currently owns.
      m_server.deactivateViews(nullptr);
      m_server.refreshOutputPolicies();
      return true;
    }
    return false;
  }

  void FocusManager::refocus() {
    if (m_server.sessionLocked()) {
      return;
    }
    if (LayerSurface* layer = exclusiveKeyboardLayer()) {
      wlr_surface* focusedSurface = m_server.seat()->wlr()->keyboard_state.focused_surface;
      if (focusedSurface != nullptr && focusedSurface->mapped && LayerSurface::fromSurface(focusedSurface) == layer) {
        // Infrastructure changes must not replace this layer's popup with its
        // root surface. Explicit interactions still call focus() directly.
        m_server.deactivateViews(nullptr);
        m_server.refreshOutputPolicies();
        return;
      }
      layer->focus();
      return;
    }
    // A layer that lost keyboard interactivity must not keep the seat while the overview owns the keyboard. Focusing
    // a window during the overview updates its chrome without sending a seat enter, so clear the stale layer first.
    if (const Overview* overview = m_server.overview(); overview != nullptr && overview->active()) {
      wlr_surface* focusedSurface = m_server.seat()->wlr()->keyboard_state.focused_surface;
      if (LayerSurface* layer = LayerSurface::fromSurface(focusedSurface);
          layer != nullptr && !layer->acceptsKeyboard()) {
        clearKeyboardFocus();
      }
    }
    // A window chosen under a released exclusive layer wins over the pointer output's workspace focus, unless a
    // window took the keyboard meanwhile.
    if (View::fromSurface(m_server.seat()->wlr()->keyboard_state.focused_surface) == nullptr) {
      if (View* deferred = takeDeferredView()) {
        focusView(deferred, m_deferredReason);
        return;
      }
    }
    if (retainCurrentKeyboardFocus()) {
      return;
    }
    if (ScratchpadManager* pad = m_server.scratchpadManager();
        pad != nullptr && pad->refocusActive(m_server.outputFromWlr(m_server.preferredOutput()))) {
      return;
    }
    // Focus that last sat on a scratchpad still visible on the pointer output
    // returns there, e.g. when an exclusive layer releases the seat.
    if (ScratchpadManager* pad = m_server.scratchpadManager()) {
      if (View* view = pad->focusedOn(m_server.outputFromWlr(m_server.preferredOutput()))) {
        focusView(view);
        return;
      }
    }
    refocusFallback(nullptr);
  }

  void FocusManager::noteSeatHandoffToLayer(View* from) {
    if (from == nullptr) {
      return;
    }
    m_deferredView = from->placementRoot();
    m_deferredReason = FocusReason::Refocus;
  }

  View* FocusManager::takeDeferredView() {
    View* candidate = std::exchange(m_deferredView, nullptr);
    // Keybinds still run under the layer: a window minimized or left on an inactive workspace meanwhile must not be
    // brought back, exactly as retainCurrentKeyboardFocus() would not keep it.
    if (candidate == nullptr
        || !candidate->mapped()
        || !candidate->acceptsKeyboardFocus()
        || candidate->placementRoot()->minimized()
        || (!candidate->onActiveWorkspace() && !candidate->pinned())) {
      return nullptr;
    }
    return candidate;
  }

  void FocusManager::forgetView(View* view) {
    if (m_hoverRaiseView == view) {
      cancelHoverRaise();
    }
    if (m_deferredView == view) {
      m_deferredView = nullptr;
    }
  }

  void FocusManager::refocus(Output* preferred) {
    // If a scratchpad is open and it already has focus, don't steal it.
    auto* surface = m_server.seat()->wlr()->keyboard_state.focused_surface;
    auto* focused = View::fromSurface(surface);
    auto* pad = m_server.scratchpadManager();
    if (preferred != nullptr
        && surface != nullptr
        && surface->mapped
        && focused != nullptr
        && focused->mapped()
        && focused->onActiveWorkspace()
        && pad != nullptr
        && pad->contains(focused)
        && pad->outputFor(focused) == preferred) {
      return;
    }
    Output* scratchpadOutput = preferred != nullptr ? preferred : m_server.outputFromWlr(m_server.preferredOutput());
    if (pad != nullptr && pad->refocusActive(scratchpadOutput)) {
      return;
    }
    refocusExplicit(preferred);
  }

  void FocusManager::refocusExplicit(Output* preferred) {
    if (m_server.sessionLocked()) {
      return;
    }
    Output* output = preferred != nullptr ? preferred : m_server.outputFromWlr(m_server.preferredOutput());
    if (ScratchpadManager* pad = m_server.scratchpadManager()) {
      // A modal scratchpad owns its output's input, so explicit focus lands in it rather than behind it.
      if (exclusiveKeyboardLayer() == nullptr && pad->modalOn(output) && pad->focusOn(output)) {
        return;
      }
      pad->deactivateOn(output);
    }
    if (LayerSurface* layer = exclusiveKeyboardLayer()) {
      layer->focus();
      return;
    }

    refocusFallback(preferred);
  }

  void FocusManager::refocusFallback(Output* preferred) {
    const auto focusMappedOn = [this](Output* output) -> bool {
      if (output == nullptr || output->workspaceGroup() == nullptr) {
        return false;
      }
      Workspace* workspace = output->workspaceGroup()->active();
      if (workspace == nullptr) {
        return false;
      }
      if (View* focused = workspace->focusedView(); focused != nullptr
          && focused->mapped()
          && focused->onActiveWorkspace()
          && !focused->minimized()
          && focused->inputDelegate()->acceptsKeyboardFocus()) {
        focusView(focused, FocusReason::Refocus);
        return true;
      }
      for (const auto& entry : m_server.registry().placementRoots()) {
        if (entry->mapped()
            && !entry->minimized()
            && entry->workspace() == workspace
            && entry->inputDelegate()->acceptsKeyboardFocus()) {
          focusView(entry.get(), FocusReason::Refocus);
          return true;
        }
      }
      // A scratchpad shown over an empty workspace is all that is left to focus there.
      ScratchpadManager* pad = m_server.scratchpadManager();
      return pad != nullptr && pad->focusOn(output);
    };

    if (preferred != nullptr) {
      if (focusMappedOn(preferred)) {
        return;
      }
      // Empty workspace on this output: clear focus instead of highlighting another display.
      clearKeyboardFocus();
      return;
    }

    Output* underCursor = m_server.outputFromWlr(m_server.preferredOutput());
    if (focusMappedOn(underCursor)) {
      return;
    }
    // Stay on the pointer's output: never steal focus onto another display when
    // this one has no mapped window (closing the last window on DP-1, empty WS, …).
    clearKeyboardFocus();
  }

  void FocusManager::deactivateViews(View* except) {
    if (m_hoverRaiseView != nullptr && m_hoverRaiseView->inputDelegate() != except) {
      cancelHoverRaise();
    }
    for (const auto& entry : m_server.registry().all()) {
      if (entry.get() == except || !entry->mapped()) {
        continue;
      }
      if (entry->scheduledActivated()) {
        entry->setActivatedState(false);
      }
      entry->setBorderFocused(false);
      entry->setForeignActivated(false);
    }
  }

  void FocusManager::clearKeyboardFocus() {
    deactivateViews(nullptr);
    wlr_seat* seat = m_server.seat()->wlr();
    // Overview and other compositor-owned states must not leave an xdg popup
    // grab intercepting both this clear and the later focus restoration. Keep
    // an active data-device drag intact because its completion performs an
    // explicit focus replay.
    if (seat->drag == nullptr && wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
    }
    m_server.keyboards().notifyClearFocus();
    m_server.refreshOutputPolicies();
  }

  void FocusManager::clearNormalFocus() {
    // A lock takes the whole seat, so the pointer goes too. Everything else is
    // the same teardown as clearKeyboardFocus.
    m_server.cursor()->clearPointerFocusOverridingGrab();
    clearKeyboardFocus();
  }

  SceneHit FocusManager::sceneHitAt(double lx, double ly) const {
    SceneHit hit{.lx = lx, .ly = ly};
    // A carried toplevel is skipped, so data-device hit testing and motion reach the surface beneath it.
    const View* carried = m_server.cursor()->toplevelDragView();
    hit.node = wlr_scene_node_at_excluding(
        &m_server.scene()->tree.node, lx, ly, &hit.sx, &hit.sy,
        carried != nullptr ? &carried->sceneTree()->node : nullptr
    );
    return hit;
  }

  std::optional<SsdFrameHit> FocusManager::ssdFrameAt(const SceneHit& hit) const {
    if (m_server.sessionLocked()) {
      return std::nullopt;
    }
    wlr_scene_node* node = hit.node;
    if (node == nullptr) {
      return std::nullopt;
    }
    for (wlr_scene_tree* tree = node->parent; tree != nullptr; tree = tree->node.parent) {
      SceneNode* tag = sceneNodeFrom(tree->node.data);
      if (tag == nullptr) {
        continue;
      }
      if (tag->kind != SceneNodeKind::View) {
        return std::nullopt;
      }
      auto* view = static_cast<View*>(tag);
      if (!view->mapped()
          || view->minimized()
          || (!view->pinned() && !view->onActiveWorkspace())
          || view->ssdFrame() == nullptr
          || !view->ssdFrame()->contains(node)) {
        return std::nullopt;
      }
      const auto point = view->ssdFramePointAt(hit.lx, hit.ly);
      if (point.part == SsdFramePart::None) {
        return std::nullopt;
      }
      return SsdFrameHit{view, point.part, point.edges};
    }
    return std::nullopt;
  }

  View* FocusManager::viewAt(const SceneHit& hit, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer) {
    if (layer != nullptr) {
      *layer = nullptr;
    }

    wlr_scene_node* node = hit.node;
    if (node == nullptr) {
      return nullptr;
    }
    *sx = hit.sx;
    *sy = hit.sy;
    if (node->type != WLR_SCENE_NODE_BUFFER) {
      return nullptr;
    }

    wlr_scene_buffer* sceneBuffer = wlr_scene_buffer_from_node(node);
    wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(sceneBuffer);
    if (sceneSurface == nullptr) {
      return nullptr;
    }

    *surface = sceneSurface->surface;
    wlr_scene_tree* tree = node->parent;
    SceneNode* sceneNode = nullptr;
    while (tree != nullptr && (sceneNode = sceneNodeFrom(tree->node.data)) == nullptr) {
      tree = tree->node.parent;
    }
    if (sceneNode == nullptr) {
      return nullptr;
    }

    if (sceneNode->kind == SceneNodeKind::LockSurface) {
      return nullptr;
    }
    if (m_server.sessionLocked()) {
      *surface = nullptr;
      return nullptr;
    }
    if (sceneNode->kind == SceneNodeKind::LayerSurface) {
      if (layer != nullptr) {
        *layer = static_cast<LayerSurface*>(sceneNode);
      }
      return nullptr;
    }
    auto* view = static_cast<View*>(sceneNode);
    // Workspace transitions, scratchpad fade-outs, and minimize fades keep a hidden view's scene enabled until the
    // animation finishes. They are visual snapshots, not interactive windows.
    if (view->minimized() || (!view->pinned() && !view->onActiveWorkspace())) {
      *surface = nullptr;
      return nullptr;
    }
    // A modal scratchpad owns its output's pointer: the windows behind it are reached by dismissing it.
    if (ScratchpadManager* pad = m_server.scratchpadManager(); pad != nullptr
        && !view->pinned()
        && !pad->contains(view)
        && pad->modalOn(m_server.outputFromWlr(wlr_output_layout_output_at(m_server.outputLayout(), hit.lx, hit.ly)))) {
      *surface = nullptr;
      return nullptr;
    }
    // A window with a dialog attached gets no pointer, the way it gets no keyboard. The view is still reported so a
    // press on it focuses the dialog and a Mod-drag moves it.
    if (view->blocked()) {
      *surface = nullptr;
    }
    return view;
  }

  Workspace* activeWorkspace(Server& server) {
    Output* output = server.outputFromWlr(server.preferredOutput());
    if (output == nullptr || output->workspaceGroup() == nullptr) {
      return nullptr;
    }
    return output->workspaceGroup()->active();
  }

  View* seatFocusedWindow(Server& server) {
    return View::fromSurface(server.seat()->wlr()->keyboard_state.focused_surface);
  }

  View* focusedScratchpadWindow(Server& server) {
    View* view = seatFocusedWindow(server);
    ScratchpadManager* scratchpad = server.scratchpadManager();
    return view != nullptr && scratchpad != nullptr && scratchpad->contains(view) ? view : nullptr;
  }

  bool scratchpadHoldsFocus(Server& server) {
    if (focusedScratchpadWindow(server) != nullptr) {
      return true;
    }
    ScratchpadManager* scratchpad = server.scratchpadManager();
    return seatFocusedWindow(server) == nullptr
        && scratchpad != nullptr
        && !scratchpad->activeOn(server.outputFromWlr(server.preferredOutput())).empty();
  }

  View* focusedWindow(Server& server) {
    if (View* view = seatFocusedWindow(server)) {
      return view;
    }
    if (scratchpadHoldsFocus(server)) {
      return nullptr;
    }
    Workspace* workspace = activeWorkspace(server);
    return workspace != nullptr ? workspace->focusedView() : nullptr;
  }

} // namespace umbriel
