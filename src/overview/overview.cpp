#include "overview/overview.h"

#include "config/config.h"
#include "config/keybind_action.h"
#include "core/animation_clock.h"
#include "core/easing.h"
#include "core/event_time.h"
#include "core/log.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "core/tracy.h"
#include "focus/focus_manager.h"
#include "layer/layer_surfaces.h"
#include "overview/card.h"
#include "overview/output_presentation.h"
#include "overview/preview_hits.h"
#include "overview/spread.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/scene_roots.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/window_commands.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("overview");

    // The key that does in the spread and the switcher what a directional focus action does on the desktop.
    std::optional<uint32_t> directionKey(KeybindAction action) {
      switch (action) {
      case KeybindAction::WindowFocusLeft:
      case KeybindAction::WindowFocusOrOutputLeft:
        return XKB_KEY_Left;
      case KeybindAction::WindowFocusRight:
      case KeybindAction::WindowFocusOrOutputRight:
        return XKB_KEY_Right;
      case KeybindAction::WindowFocusUp:
      case KeybindAction::WindowFocusOrOutputUp:
      case KeybindAction::WindowFocusOrWorkspaceUp:
        return XKB_KEY_Up;
      case KeybindAction::WindowFocusDown:
      case KeybindAction::WindowFocusOrOutputDown:
      case KeybindAction::WindowFocusOrWorkspaceDown:
        return XKB_KEY_Down;
      default:
        return std::nullopt;
      }
    }

    bool focusesOutput(KeybindAction action) {
      return action == KeybindAction::OutputFocusLeft
          || action == KeybindAction::OutputFocusRight
          || action == KeybindAction::OutputFocusUp
          || action == KeybindAction::OutputFocusDown;
    }
  } // namespace

  Overview::Overview(
      const SessionContext& session, const SceneContext& scene, const Desktop& desktop, FocusManager& focus,
      const SurfaceTraits& surfaces, OverviewHooks hooks
  )
      : m_session(session), m_desktop(desktop), m_focus(focus), m_hooks(std::move(hooks)),
        m_search(session.seat.seat()->display, session.seat.seat()->keyboard_state.events.focus_change),
        m_icons(wl_display_get_event_loop(session.seat.seat()->display), [this] { refreshAppIcons(); }),
        m_context{.scene = scene, .surfaces = surfaces, .icons = m_icons}, m_hidden(scene, desktop),
        m_stage(m_context, desktop.views, desktop.layers, desktop.workspaces, m_zoom, m_hooks),
        m_drag(m_stage, m_navigation, m_pointer, focus, m_hooks),
        m_navigation(
            m_stage, m_drag, m_pointer, focus,
            {.recent = desktop.views, .overview = *this, .hold = m_hooks.pointer.hold}
        ),
        m_pointer(m_stage, m_drag, m_navigation, m_hooks),
        m_switcher(m_session, m_context, desktop.views, focus, m_hooks, [this] { return makeRoomForSwitcher(); }) {
    m_context.scene.clock.add(this);
  }

  Overview::~Overview() = default;

  void Overview::shutdown() {
    m_context.scene.clock.remove(this);
    if (m_zoom.active()) {
      teardown();
    }
  }

  // -: open/close

  bool Overview::inputFree() const {
    if (m_session.state.hidden()) {
      return false;
    }
    if (m_session.seat.seat()->drag != nullptr) {
      kLog.debug("overview open ignored during active client drag");
      return false;
    }
    return true;
  }

  bool Overview::makeRoomForSwitcher() {
    if (!inputFree() || m_desktop.layers.exclusiveKeyboard() != nullptr) {
      return false;
    }
    if (!switching()) {
      forceClose();
    }
    return true;
  }

  bool Overview::beginPresentation(bool spread) {
    UMBRIEL_ZONE("Overview::beginPresentation");
    DesktopOutput* preferred = m_context.scene.outputs.preferred();
    if (preferred == nullptr || !inputFree()) {
      return false;
    }
    m_hooks.pointer.endGrab();
    // An in-flight three-finger switch settles on the filmstrip instead of the hidden desktop slide. Before the cards
    // are built: reconciling dynamic workspaces must not invalidate them midway.
    const SwipePick swipe = m_hooks.takeSwipe();
    m_hidden.settle(swipe);
    // The spread fades the bottom layer out, which takes copies even without wallpaper previews.
    const bool mirrorBottomLayer = spread || config().overview.workspaceWallpaper;
    if (!m_stage.build(
            spread ? std::make_unique<Spread>(m_stage, m_focus, m_desktop.scratchpads, m_hooks, *preferred) : nullptr,
            mirrorBottomLayer
        )) {
      m_stage.clear();
      return false;
    }
    m_hooks.pointer.dropWheelTravel();
    m_hidden.hidePads();

    m_zoom.begin();
    m_pendingFocus = nullptr;
    m_pointerOutput = preferred;
    if (Spread* mode = m_stage.spread()) {
      if (const Workspace* workspace = m_stage.preferredWorkspace()) {
        mode->startOn(workspace->focusedView());
      }
    }
    m_session.events.changed(StateEvent::Overview);

    m_hidden.presentWindows();
    if (OutputPresentation* output = swipe.group != nullptr ? m_stage.on(swipe.group->output()) : nullptr) {
      // Read the row after activating it: reconciling may have dropped the workspace the swipe left.
      const auto row = static_cast<double>(swipe.target->index());
      output->scrollTo(row + swipe.offset);
      m_stage.moveRows(*output, row, swipe.velocity);
    }
    m_stage.rearrange();
    m_hidden.hide(mirrorBottomLayer);

    m_focus.clearKeyboardFocus();
    activateLiveTarget();
    m_hooks.pointer.releaseWindows();
    m_hooks.pointer.cursorChanged();

    m_stage.layout();
    m_context.scene.roots.setEnabled(SceneRoot::OverviewBlur, true);
    for (const auto& output : m_stage.outputs()) {
      output->output().markBlurBackgroundDirty();
    }
    kLog.debug("overview opened on {} output(s)", m_stage.outputs().size());
    return true;
  }

  void Overview::open(bool spread) {
    UMBRIEL_ZONE("Overview::open");
    m_switcher.cancel();
    if (m_zoom.active() && this->spread() != spread) {
      forceClose();
    }
    if (!m_zoom.active()) {
      if (beginPresentation(spread)) {
        startZoom(1.0, false);
      }
      return;
    }
    m_hidden.hidePads();
    m_zoom.setClosing(false);
    m_session.events.changed(StateEvent::Overview);
    m_pendingFocus = nullptr;
    if (m_zoom.progress() < 1.0 || m_zoom.target() < 1.0) {
      startZoom(1.0, false);
    }
  }

  void Overview::toggle(bool spread) {
    if (interactive()) {
      close();
    } else {
      open(spread);
    }
  }

  void Overview::dismiss(double releaseVelocity) {
    if (switching()) {
      m_switcher.cancel();
      return;
    }
    // The spread works like a switcher: a close that is not a cancel activates the highlighted window. One that already
    // has focus on its active workspace is restored plainly, without a column reveal or a cursor warp.
    View* target = spread() ? m_stage.spread()->selected() : nullptr;
    if (target == nullptr || !target->mapped()) {
      beginClose(nullptr, releaseVelocity);
      return;
    }
    Workspace* workspace = target->workspace();
    if (workspace != nullptr && workspace->active() && workspace->focusedView() == target) {
      beginClose(target, releaseVelocity);
    } else {
      land({.workspace = workspace, .focus = target, .warpCursor = true}, releaseVelocity);
    }
  }

  void Overview::land(const OverviewLanding& landing, double releaseVelocity) {
    if (!m_zoom.open()) {
      return;
    }
    if (Workspace* workspace = landing.workspace;
        workspace != nullptr && workspace->group() != nullptr && workspace->group()->active() != workspace) {
      // No slide: the real trees are hidden, the filmstrip is the transition.
      workspace->group()->activate(workspace, false);
    }
    View* focus = landing.focus;
    if (focus != nullptr && focus->mapped()) {
      // Overview focus keeps keyboard input withheld, but it updates the workspace and starts any scrolling-column
      // reveal. Begin it before the closing zoom so both animations receive their first tick together. finishZoom
      // repeats the focus after teardown to deliver keyboard focus once the real trees own input again.
      m_focus.focusView(focus, FocusReason::PointerPress);
      if (Workspace* workspace = focus->workspace();
          workspace != nullptr && workspace->layoutConfig().scrolling.centerOnOverviewSelect) {
        centerColumn(*workspace);
      }
    }
    beginClose(focus, releaseVelocity, landing.warpCursor);
  }

  void Overview::beginClose(View* focus, double releaseVelocity, bool warpCursor) {
    if (!m_zoom.open()) {
      return;
    }
    m_hooks.pointer.dropWheelTravel();
    // A close releases any navigation mid-gesture. Input events carry monotonic milliseconds, so the release sample
    // shares their clock and bleeds the speed of fingers that came to rest before the close.
    if (m_drag.active()) {
      m_drag.end(false);
    } else {
      m_navigation.release(monotonicMsec());
    }
    if (Spread* mode = m_stage.spread()) {
      if (mode->dragging()) {
        mode->endDrag(nullptr);
      }
      mode->dropPresses();
    }
    m_pointer.reset();
    m_stage.hoverClose(nullptr);
    m_pendingFocus = focus;
    m_pendingCursorWarp = warpCursor && config().input.cursor.followsFocus && focus != nullptr;
    for (const auto& output : m_stage.outputs()) {
      const WorkspaceGroup* group = output->group();
      if (group != nullptr && group->active() != nullptr) {
        m_stage.moveRows(*output, static_cast<double>(group->active()->index()));
      }
    }
    // The pointer's output decides which workspace is focused, so a window on another one counts only if the cursor
    // follows it there.
    m_desktop.workspaces.endBrowse(m_pendingCursorWarp ? focus->workspace() : m_stage.preferredWorkspace());
    startZoom(0.0, true, releaseVelocity);
  }

  void Overview::forceClose() {
    if (switching()) {
      m_switcher.cancel();
      return;
    }
    if (!m_zoom.active()) {
      return;
    }
    m_zoom.follow(m_zoom.progress());
    for (const auto& output : m_stage.outputs()) {
      output->scrollTo(output->scroll().current());
    }
    m_drag.end(false, false);
    m_pendingFocus = nullptr;
    m_desktop.workspaces.endBrowse(m_stage.preferredWorkspace());
    teardown();
    restoreFocus(nullptr);
  }

  void Overview::startZoom(double target, bool closing, double releaseVelocity) {
    m_zoom.setClosing(closing);
    if (closing) {
      m_search.reset();
    } else {
      m_desktop.workspaces.beginBrowse();
    }
    m_session.events.changed(StateEvent::Overview);
    if (Spread* mode = m_stage.spread()) {
      // The frame's rounding margin depends on which endpoint we are approaching.
      mode->invalidateTravel();
    }
    if (m_zoom.travel(target, releaseVelocity, m_context.scene.clock.nowMsec())) {
      // Animations only tick from an output frame; kick one so an idle desktop starts the zoom.
      m_stage.scheduleFrames();
      return;
    }
    for (const auto& output : m_stage.outputs()) {
      output->scrollTo(output->scroll().target());
    }
    finishZoom();
  }

  bool Overview::tickAnimations(double nowMsec) {
    Spread* mode = m_stage.spread();
    const bool reflowTicked = mode != nullptr && mode->tick(nowMsec);
    const bool zoomTicked = m_zoom.tick(nowMsec);
    // Zoom and reflow share the same edges. Only use the last layout's half-pixel margin when the other timeline is
    // settled and the endpoints are still valid.
    const bool cellsSettled = mode == nullptr || (mode->settledCells() && !m_presentationDirty);
    if (reflowTicked && cellsSettled && !m_zoom.motion().animating() && m_zoom.progress() == 1.0) {
      mode->finishSpringTail();
    }
    if (zoomTicked && m_zoom.springing() && cellsSettled && (mode == nullptr || !mode->animating())) {
      m_zoom.finishSpringTail(m_stage.zoomTravelPixels());
    }
    bool rowsTicked = false;
    bool rowsMoving = false;
    for (const auto& output : m_stage.outputs()) {
      rowsTicked = output->tickScroll(nowMsec, m_zoom) || rowsTicked;
      rowsMoving = rowsMoving || output->scroll().animating();
    }
    if (zoomTicked || rowsTicked || reflowTicked || m_presentationDirty) {
      m_stage.layout();
    }
    if (rowsTicked || zoomTicked) {
      m_drag.refreshTarget();
    }
    m_presentationDirty = false;
    // Cards mirror their views' animation slots, whose timelines keep running after card layout settles. Persistent
    // effect clocks advance only on the card output's effect frames.
    m_stage.syncEffects();
    for (const auto& output : m_stage.outputs()) {
      m_context.scene.effects.bindAnimation(
          &output->tree()->node, AnimationEvent::Overview,
          m_zoom.motion().animating() ? m_zoom.motion() : output->scroll(), m_zoom.closing() ? -1.0F : 1.0F
      );
    }
    const bool reflowing = mode != nullptr && mode->animating();
    if (zoomTicked && !m_zoom.motion().animating()) {
      finishZoom();
    }
    return m_zoom.motion().animating() || reflowing || rowsMoving;
  }

  bool Overview::hasActiveAnimations() const {
    return m_zoom.motion().animating()
        || (m_stage.spread() != nullptr && m_stage.spread()->animating())
        || std::ranges::any_of(m_stage.outputs(), [](const auto& output) { return output->scroll().animating(); });
  }

  void Overview::finishZoom() {
    if (!m_zoom.closing()) {
      m_stage.layout();
      return;
    }
    View* focus = std::exchange(m_pendingFocus, nullptr);
    const bool warpCursor = std::exchange(m_pendingCursorWarp, false);
    // The real trees stay hidden until teardown, so a workspace switch during the close runs as the row scroll. The
    // close still ends with the zoom, so binds keep their timing; a row still travelling hands its offset and velocity
    // to the real slide. beginClose retargets each row to the active workspace, so a row resting there is not carried.
    const std::vector<HiddenDesktop::Slide> slides = HiddenDesktop::travelling(m_stage.outputs());
    teardown();
    m_hidden.resume(slides);
    restoreFocus(focus);
    if (warpCursor
        && focus != nullptr
        && focus->mapped()
        && m_focus.seatWindow() == focus->attachment().inputDelegate()) {
      m_hooks.pointer.warpTo(*focus);
    }
  }

  void Overview::restoreFocus(View* focus) {
    if (focus != nullptr && focus->mapped()) {
      m_focus.focusView(focus, FocusReason::PointerPress);
    } else {
      m_focus.refocus();
    }
    // Focus chrome changed while the windows were hidden (the live target moved during the overview, focus returned
    // during the close or just now), so they reappear with the settled result.
    for (const auto& view : m_desktop.views.all()) {
      view->focusChrome().settle();
    }
  }

  void Overview::teardown() {
    m_search.reset();
    m_drag.reset();
    m_hooks.pointer.dropWheelTravel();
    m_navigation.cancel();
    m_pointer.reset();
    m_stage.clear();
    m_hidden.show();

    m_zoom.reset();
    m_pointerOutput = nullptr;
    m_session.events.changed(StateEvent::Overview);
    m_hooks.pointer.cursorChanged();
    m_presentationDirty = false;
    m_gestureOpenedHere = false;
    m_hidden.returnPads();
    m_desktop.workspaces.reconcileDynamic();
    m_hooks.drawnWindowsChanged();
  }

  // -: gesture

  void Overview::gestureUpdate(double progress, bool spread) {
    if (switching()) {
      return;
    }
    if (!m_zoom.active()) {
      if (progress <= 0.0 || !beginPresentation(spread)) {
        return;
      }
      m_gestureOpenedHere = true;
    }
    // Catching the closing overview again keeps it, so the pads stay hidden.
    m_hidden.setPadsReturn(false);
    m_zoom.follow(m_zoom.progress());
    for (const auto& output : m_stage.outputs()) {
      output->scrollTo(output->scroll().current());
    }
    m_zoom.setClosing(false);
    m_desktop.workspaces.beginBrowse();
    m_session.events.changed(StateEvent::Overview);
    m_zoom.follow(progress);
    m_stage.layout();
  }

  void Overview::gestureEnd(bool commitOpen, double releaseVelocity) {
    if (switching() || !m_zoom.active()) {
      return;
    }
    // An opening swipe abandoned before it committed is a cancel, not a choice.
    const bool abandonedOpen = std::exchange(m_gestureOpenedHere, false);
    if (commitOpen) {
      startZoom(1.0, false, releaseVelocity);
    } else if (abandonedOpen) {
      m_hidden.setPadsReturn(true);
      beginClose(nullptr, releaseVelocity);
    } else {
      dismiss(releaseVelocity);
    }
  }

  // -: windows, workspaces and outputs

  bool Overview::presentsLive(const View* view) const {
    if (switching()) {
      return m_switcher.presentsLive(view);
    }
    return m_zoom.active() && (spread() || !view->presentationSuppressed()) && m_stage.card(view) != nullptr;
  }

  void Overview::refreshAppIcons(const View* changed) {
    if (switching()) {
      m_switcher.refreshIcons(changed);
    } else if (spread()) {
      m_stage.refreshIcons(changed);
    }
  }

  void Overview::onViewMapped(View* view) {
    if (switching()) {
      m_switcher.refresh();
      return;
    }
    if (!m_zoom.active() || !view->mapped() || (view->placement().pinned() && !spread())) {
      return;
    }
    if (view->attachment().attached()) {
      onViewAttachmentsChanged(view->attachment().root());
      return;
    }
    if (m_stage.on(view->workspace()) != nullptr && m_stage.card(view) == nullptr) {
      m_stage.addCard(*view);
      m_stage.rearrange();
    }
  }

  void Overview::onViewAttachmentsChanged(View* parent) {
    if (switching()) {
      m_switcher.refresh();
      return;
    }
    if (!m_zoom.active() || parent == nullptr) {
      return;
    }
    if (OverviewCard* card = m_stage.card(parent->attachment().root())) {
      // The card's own surfaces stay; the dialogs' are mirrored again from the current attachments.
      card->rebuildDialogs();
      m_stage.layout(card->owner());
    }
  }

  void Overview::onViewPinnedChanged(View* view) {
    if (switching()) {
      m_switcher.refresh();
      return;
    }
    if (!m_zoom.active() || !view->mapped()) {
      return;
    }
    if (spread()) {
      view->opacity().setOverviewOpacity(1.0F);
      m_stage.rebuildCard(*view);
      m_stage.rearrange();
      return;
    }
    // A pinned window shows through the overview only at the desktop chrome's alpha; a card mirrors full opacity.
    view->opacity().setOverviewOpacity(view->placement().pinned() ? m_zoom.desktopChromeAlpha() : 1.0F);
    const OverviewCard* card = m_stage.card(view);
    OutputPresentation* output = card != nullptr ? &card->owner() : m_stage.on(view->workspace());
    if (view->placement().pinned()) {
      if (card == nullptr) {
        return;
      }
      m_pointer.cardGone(view);
      m_pointer.endPanOn(view);
      m_drag.dropTargetGone(view);
      if (m_drag.carries(view)) {
        m_drag.abandon(/*closing=*/false);
      }
      m_stage.badges().forget(view);
      m_stage.dropCard(*view);
    } else if (card == nullptr) {
      m_stage.addCard(*view);
    }
    if (output != nullptr) {
      m_stage.layout(*output);
    }
    m_stage.rearrange();
  }

  void Overview::onViewFloatingChanged(View* view) {
    if (switching()) {
      m_switcher.refresh();
      return;
    }
    if (!m_zoom.active() || !view->mapped() || (view->placement().pinned() && !spread())) {
      return;
    }
    // Rebuild, so the card takes the window's new place in the stack.
    m_pointer.cardGone(view);
    if (m_drag.carries(view)) {
      m_drag.abandon(/*closing=*/false);
    }
    m_stage.rebuildCard(*view);
    m_stage.rearrange();
  }

  void Overview::onViewUnmapped(View* view, bool animateClose) {
    if (switching()) {
      m_switcher.refresh(view);
      return;
    }
    if (!m_zoom.active()) {
      return;
    }
    if (m_pendingFocus == view) {
      m_pendingFocus = nullptr;
    }
    m_stage.badges().forget(view);
    m_pointer.forget(view);
    m_drag.forget(view);
    if (m_drag.carries(view)) {
      m_drag.abandon(/*closing=*/true);
    }
    if (animateClose && !spread()) {
      m_stage.snapshotCard(*view);
    }
    m_stage.dropCard(*view);
    Workspace* workspace = view->workspace();
    if (workspace != nullptr && workspace->focusedView() == view) {
      focusSurvivor(*workspace, *view);
    }
    if (OutputPresentation* output = m_stage.on(workspace)) {
      m_stage.layout(*output);
    }
    m_stage.rearrange();
  }

  // The overview keeps the focus chrome while it owns the seat, so a closed focused window hands focus to the nearest
  // survivor now rather than at zoom-out. Asked before layout detachment so the closing view still identifies its row
  // and column; the replacement is its predecessor, or the next neighbor at the leading edge.
  void Overview::focusSurvivor(Workspace& workspace, View& closing) {
    View* replacement = workspace.focusMemory().successorOf(&closing);
    if (replacement != nullptr) {
      // The layout judges the pair once this column is gone, so the reveal this unblocks may only fit the survivor.
      workspace.noteRemovalOfFocusedColumn(workspace.layout().columnOf(&closing));
      if (workspace.active()) {
        m_focus.focusView(replacement, FocusReason::Startup);
        return;
      }
    }
    workspace.setFocusedView(replacement);
    if (OutputPresentation* output = m_stage.on(&workspace)) {
      m_stage.restack(*output);
    }
  }

  void Overview::onViewWorkspaceChanged(View* view) {
    if (switching()) {
      m_switcher.refresh();
      return;
    }
    if (!m_zoom.active() || !view->mapped()) {
      return;
    }
    if (view->placement().pinned()) {
      onViewPinnedChanged(view);
      return;
    }
    if (m_stage.on(view->workspace()) == nullptr) {
      m_pointer.cardGone(view);
      m_pointer.forgetPanned(view);
      if (m_drag.carries(view)) {
        m_drag.abandon(/*closing=*/false);
      }
    }
    m_stage.moveCard(*view);
    m_stage.rearrange();
  }

  void Overview::onWorkspaceActivated(WorkspaceGroup* group) {
    if (switching()) {
      m_switcher.refresh();
      return;
    }
    if (!m_zoom.active() || group->active() == nullptr) {
      return;
    }
    if (m_navigation.on(group->output())) {
      m_navigation.cancel();
    }
    OutputPresentation* output = m_stage.on(group->output());
    if (output == nullptr) {
      return;
    }
    output->setActiveRow(group->active()->index());
    const auto row = static_cast<double>(output->activeRow());
    if (std::abs(output->scroll().target() - row) < 0.001 && output->scroll().animating()) {
      return;
    }
    if (m_zoom.closing()) {
      m_pendingFocus = nullptr;
    }
    if (!m_stage.moveRows(*output, row)) {
      m_drag.refreshTarget();
    }
    m_stage.rearrange();
  }

  void Overview::onWorkspaceArranged(Workspace* workspace) {
    if (OutputPresentation* output = m_zoom.active() ? m_stage.on(workspace) : nullptr) {
      m_stage.layout(*output);
      m_drag.refreshTarget();
    }
  }

  void Overview::onWorkspaceInventoryChanged(WorkspaceGroup* group) {
    if (!m_zoom.active()) {
      return;
    }
    if (Spread* mode = m_stage.spread()) {
      mode->invalidate();
    }
    if (m_navigation.on(group->output())) {
      m_navigation.cancel();
    }
    m_drag.dropPrunedRow();
    if (OutputPresentation* output = m_stage.on(group->output())) {
      output->syncRows();
      m_stage.layout(*output);
      m_stage.rearrange();
    }
  }

  void Overview::onFocusChanged() {
    if (switching() || !m_zoom.active()) {
      return;
    }
    m_navigation.cancel();
    if (m_zoom.closing()) {
      m_pendingFocus = nullptr;
    }
    // A focus restacks the real windows, hidden while the overview is up: the cards show the new order.
    m_stage.restack();
    m_stage.layout();
  }

  void Overview::refreshEffectBindings() { m_stage.syncEffects(); }

  void Overview::onViewPresentationChanged(View* view) {
    if (switching()) {
      m_switcher.onPresentationChanged(view);
    } else if (m_zoom.active() && m_stage.on(view->workspace()) != nullptr) {
      m_presentationDirty = true;
    }
  }

  void Overview::onDesktopLayerChanged(DesktopOutput* output) {
    // The layout resolves the mirrored stack again before placing the rows.
    if (OutputPresentation* presentation = m_zoom.active() ? m_stage.on(output) : nullptr) {
      m_stage.layout(*presentation);
    }
  }

  void Overview::onOutputRemoved(DesktopOutput* output) {
    if (switching()) {
      m_switcher.cancel();
      return;
    }
    if (spread()) {
      // Close before an output or its workspace group can invalidate origins and card owners.
      forceClose();
      return;
    }
    m_navigation.leave(output);
    OutputPresentation* presentation = m_zoom.active() ? m_stage.on(output) : nullptr;
    if (presentation == nullptr) {
      return;
    }
    m_drag.leave(*presentation);
    m_pointer.leave(*presentation);
    m_stage.remove(*presentation);
    if (m_stage.outputs().empty()) {
      forceClose();
    } else {
      m_stage.rearrange();
    }
  }

  void Overview::activateLiveTarget() {
    if (View* target = m_stage.liveTarget()) {
      target->attachment().inputDelegate()->activation().focus(false, false);
    } else {
      m_focus.deactivateViews();
    }
  }

  // -: pointer

  bool Overview::dragging() const {
    return m_drag.active() || m_pointer.panning() || (spread() && m_stage.spread()->dragging());
  }

  bool Overview::hasPointerPress() const {
    // Presses consumed by the overview never reach the seat, including those below the drag threshold.
    return dragging()
        || m_pointer.pressed()
        || m_stage.pressedClose() != nullptr
        || (spread() && m_stage.spread()->pressed());
  }

  const char* Overview::desiredCursor() const {
    if (m_drag.active() || m_pointer.panned() || (spread() && m_stage.spread()->dragging())) {
      return "grabbing";
    }
    return m_stage.hoveredClose() != nullptr || m_switcher.hovering() ? "pointer" : nullptr;
  }

  void Overview::handleButton(uint32_t button, bool pressed, double lx, double ly, uint32_t timeMsec) {
    if (switching()) {
      m_switcher.handleButton(button, pressed, lx, ly);
      return;
    }
    if (pressed) {
      m_navigation.cancel();
    }
    if (!m_zoom.open()) {
      return; // Swallow everything while zooming back in.
    }
    Spread* mode = m_stage.spread();
    const std::optional<OverviewLanding> landing = mode != nullptr
        ? mode->handleButton(button, pressed, lx, ly)
        : m_pointer.button(button, pressed, lx, ly, timeMsec);
    if (landing) {
      land(*landing);
    }
  }

  void Overview::handleMotion(double lx, double ly, uint32_t timeMsec, bool positionChanged) {
    if (switching()) {
      m_switcher.handleMotion(lx, ly);
      return;
    }
    if (!m_zoom.open()) {
      return;
    }
    const OverviewCard* closing = m_drag.active() ? nullptr : closeButtonAt(m_stage, lx, ly);
    m_stage.hoverClose(closing != nullptr ? &closing->view() : nullptr);
    if (Spread* mode = m_stage.spread()) {
      mode->handleMotion(lx, ly, positionChanged);
      return;
    }
    // The live target resolves through the output under the pointer, and the overview owns motion while it is up:
    // repaint when the pointer crosses outputs, whether by hand or through the warp a keybind performs to change
    // output.
    if (DesktopOutput* output = m_context.scene.outputs.at(lx, ly); output != m_pointerOutput) {
      m_pointerOutput = output;
      activateLiveTarget();
      m_stage.layout();
    }
    m_pointer.motion(lx, ly, timeMsec);
  }

  void Overview::handleAxisNotch(bool vertical, double direction, double lx, double ly) {
    if (switching()) {
      m_switcher.handleAxisNotch(vertical, direction);
    } else if (!spread()) {
      m_navigation.step(vertical, direction < 0 ? -1 : 1, lx, ly);
    }
  }

  void Overview::handleTouchpadAxis(
      wlr_pointer* pointer, bool vertical, double delta, uint32_t timeMsec, double lx, double ly
  ) {
    if (switching()) {
      m_switcher.handleTouchpadAxis(vertical, delta);
    } else {
      m_navigation.axis(pointer, vertical, delta, timeMsec, lx, ly);
    }
  }

  Workspace* Overview::pointerScrollWorkspace(double lx, double ly) const {
    if (spread() || !m_zoom.open()) {
      return nullptr;
    }
    const auto hit = rowAt(m_stage, lx, ly, RowReach::Strip);
    return hit ? hit->workspace : nullptr;
  }

  // -: keyboard

  bool Overview::finishKey(const OverviewKeyResult& result) {
    if (result.landing) {
      land(*result.landing);
    }
    return result.handled;
  }

  bool Overview::handleModeKey(uint32_t keysym) {
    return switching() ? m_switcher.handleKey(keysym) : finishKey(m_stage.spread()->handleKey(keysym));
  }

  bool Overview::handleKeybindAction(KeybindAction action) {
    const std::optional<uint32_t> direction = directionKey(action);
    if (interactive() && (switching() || spread())) {
      if (direction) {
        return handleModeKey(*direction);
      }
      if (action == KeybindAction::WindowFocusNext) {
        return handleModeKey(XKB_KEY_Tab);
      }
      if (action == KeybindAction::WindowClose) {
        return handleModeKey(XKB_KEY_Delete);
      }
    }
    if (m_zoom.closing() && (direction || focusesOutput(action))) {
      m_pendingFocus = nullptr;
    }
    if (direction && interactive() && m_stage.badges().typing()) {
      m_stage.badges().clearTyped();
    }
    return false;
  }

  bool Overview::handleFallbackKey(uint32_t keysym, uint32_t modifiers) {
    if (switching()) {
      return m_switcher.handleKey(keysym);
    }
    const uint32_t mods = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    if (!m_zoom.open() || (mods & ~(WLR_MODIFIER_SHIFT | WLR_MODIFIER_MOD5)) != 0) {
      return false;
    }
    // Once a search starts, a fast second digit belongs to the query, not a window badge.
    if (m_search.continueSearch(keysym, (mods & WLR_MODIFIER_SHIFT) != 0)) {
      return true;
    }
    ShortcutBadges& badges = m_stage.badges();
    if (mods == 0 && !dragging() && finishKey(badges.handleKey(keysym))) {
      return true;
    }
    if (!dragging() && m_search.start(keysym)) {
      if (badges.typing()) {
        badges.clearTyped();
      }
      return true;
    }
    if (mods != 0) {
      return false;
    }
    if (spread()) {
      return handleModeKey(keysym);
    }
    switch (keysym) {
    case XKB_KEY_Escape:
      close();
      return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      badges.clearTyped();
      if (Workspace* workspace = m_stage.preferredWorkspace()) {
        land({.workspace = workspace, .focus = workspace->focusedView()});
      }
      return true;
    case XKB_KEY_Left:
      return handleArrow(-1, true, KeybindAction::WindowFocusLeft);
    case XKB_KEY_Right:
      return handleArrow(1, true, KeybindAction::WindowFocusRight);
    case XKB_KEY_Up:
      return handleArrow(-1, false, KeybindAction::WindowFocusUp);
    case XKB_KEY_Down:
      return handleArrow(1, false, KeybindAction::WindowFocusDown);
    default:
      return false;
    }
  }

  // Local windows first, exactly like the composite focus actions. Only an arrow pointing along the output's workspace
  // axis falls through to a workspace step.
  bool Overview::handleArrow(int sign, bool horizontal, KeybindAction action) {
    Workspace* workspace = m_stage.preferredWorkspace();
    if (workspace == nullptr || workspace->group() == nullptr) {
      return true;
    }
    const bool alongRows = (workspace->group()->workspaceAxis() == WorkspaceAxis::Horizontal) == horizontal;
    const View* neighbor = m_navigation.windowTowards(*workspace, horizontal, sign);
    if (neighbor != nullptr || !alongRows) {
      return m_hooks.runAction(action);
    }
    m_stage.badges().clearTyped();
    m_navigation.selectRelative(sign, workspace->group()->output());
    return true;
  }

} // namespace umbriel
