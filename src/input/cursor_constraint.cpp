#include "config/store.h"
#include "input/cursor.h"
#include "input/event_time.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/presentation_coords.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <cmath>

namespace {

  // A constraint belongs to the window, not to one of its surfaces. Walk popup
  // and unmanaged X11 ancestry so keyboard focus on a menu does not release a
  // lock held by the toplevel that owns it.
  wlr_surface* constraintWindowRoot(wlr_surface* surface) {
    if (surface == nullptr) {
      return nullptr;
    }
    wlr_surface* walk = wlr_surface_get_root_surface(surface);
    for (int depth = 0; walk != nullptr && depth < 64; ++depth) {
      if (wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(walk)) {
        walk = popup->parent != nullptr ? wlr_surface_get_root_surface(popup->parent) : nullptr;
        continue;
      }
      if (wlr_xwayland_surface* xsurface = wlr_xwayland_surface_try_from_wlr_surface(walk)) {
        // A managed X11 window is its own window boundary even when it is a
        // transient child; only unmanaged X11 popups share their owner's window.
        if (umbriel::View::fromSurface(walk) != nullptr
            || xsurface->parent == nullptr
            || xsurface->parent->surface == nullptr) {
          return walk;
        }
        walk = wlr_surface_get_root_surface(xsurface->parent->surface);
        continue;
      }
      return walk;
    }
    return walk;
  }

  bool sameConstraintWindow(wlr_surface* a, wlr_surface* b) {
    return a != nullptr && b != nullptr && constraintWindowRoot(a) == constraintWindowRoot(b);
  }

  bool constraintContainsPoint(const wlr_pointer_constraint_v1* constraint, double sx, double sy) {
    // Empty region means the whole surface.
    return pixman_region32_empty(&constraint->region)
        || pixman_region32_contains_point(
               &constraint->region, static_cast<int>(std::floor(sx)), static_cast<int>(std::floor(sy)), nullptr
        );
  }

} // namespace

namespace umbriel {

  void Cursor::handleNewConstraint(wlr_pointer_constraint_v1* constraint) {
    auto watch = std::make_unique<ConstraintWatch>(ConstraintWatch{
        .cursor = this,
        .constraint = constraint,
    });
    watch->setRegion.notify = onConstraintSetRegion;
    wl_signal_add(&constraint->events.set_region, &watch->setRegion);
    watch->destroy.notify = onConstraintDestroy;
    wl_signal_add(&constraint->events.destroy, &watch->destroy);
    m_constraintWatches.emplace(constraint, std::move(watch));
    wlr_surface* focused = m_server->seat()->wlr()->pointer_state.focused_surface;
    if (focused != nullptr && focused == constraint->surface) {
      updateConstraintForSurface(focused);
    }
  }

  void Cursor::clearConstraint() { setActiveConstraint(nullptr); }

  void Cursor::syncConstraintWithKeyboardFocus() {
    // Re-evaluate instead of only clearing: a lock request that arrived while
    // another window was focused must activate when its own window takes focus,
    // and a lock held by the old window must release at the same moment.
    updateConstraintForSurface(m_server->seat()->wlr()->pointer_state.focused_surface);
  }

  void Cursor::onConstraintSetRegion(wl_listener* listener, void* /*data*/) {
    ConstraintWatch* watch;
    watch = wl_container_of(listener, watch, setRegion);
    // wlroots also emits this when a resize changes the input region. The seat position is stale until the window
    // settles, and refreshPointerContents() then checks the constraint. Pinned by input/pointer_constraint_region.
    if ((watch->constraint->current.committed & WLR_POINTER_CONSTRAINT_V1_STATE_REGION) == 0) {
      return;
    }
    // wlroots emits this from inside the surface commit. Deactivating a oneshot constraint destroys it, which must not
    // happen during its own signal, and the scene has not seen the commit yet.
    watch->cursor->scheduleConstraintUpdate();
  }

  void Cursor::onConstraintDestroy(wl_listener* listener, void* /*data*/) {
    ConstraintWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    watch->cursor->handleConstraintWatchDestroy(watch);
  }

  void Cursor::handleConstraintWatchDestroy(ConstraintWatch* watch) {
    wlr_pointer_constraint_v1* constraint = watch->constraint;
    wl_list_remove(&watch->setRegion.link);
    wl_list_remove(&watch->destroy.link);
    if (m_activeConstraint == constraint) {
      handleConstraintDestroy();
    }
    m_constraintWatches.erase(constraint);
  }

  void Cursor::scheduleConstraintUpdate() {
    if (m_constraintUpdateIdle == nullptr) {
      m_constraintUpdateIdle =
          wl_event_loop_add_idle(wl_display_get_event_loop(m_server->display()), onConstraintUpdateIdle, this);
    }
  }

  void Cursor::onConstraintUpdateIdle(void* data) {
    auto* self = static_cast<Cursor*>(data);
    self->m_constraintUpdateIdle = nullptr;
    self->updateConstraintForSurface(self->m_server->seat()->wlr()->pointer_state.focused_surface);
  }

  void Cursor::handleConstraintDestroy() {
    // The client can end a lock by destroying the constraint. Apply its last
    // committed position hint before wlroots releases the constraint state.
    warpToConstraintHint(m_activeConstraint);
    m_activeConstraint = nullptr;
    m_lockedMotion = {};
    // Cursor visibility belongs to the focused client and remains valid across
    // pointer-constraint transitions. Focus loss restores the theme cursor.
  }

  void Cursor::setActiveConstraint(wlr_pointer_constraint_v1* constraint) {
    if (m_activeConstraint == constraint) {
      return;
    }

    if (m_activeConstraint != nullptr) {
      wlr_pointer_constraint_v1* previous = m_activeConstraint;
      m_activeConstraint = nullptr;
      warpToConstraintHint(previous);
      wlr_pointer_constraint_v1_send_deactivated(previous);
    }

    m_activeConstraint = constraint;
    m_lockedMotion = {};
    if (constraint == nullptr) {
      return;
    }

    wlr_pointer_constraint_v1_send_activated(constraint);
  }

  bool Cursor::warpIntoConstraintRegion(wlr_pointer_constraint_v1* constraint) {
    if (m_lockedMotion.selectionOrigin) {
      // A screenshot selection borrows the cursor and covers the surface. updateRegionCursor() checks the region again
      // once it returns the cursor. Pinned by input/pointer_constraint_region.
      return true;
    }
    wlr_seat* seat = m_server->seat()->wlr();
    int nboxes = 0;
    const pixman_box32_t* boxes = pixman_region32_rectangles(&constraint->region, &nboxes);
    const double scale = surfaceScale(constraint->surface);
    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    double chosenLx = 0;
    double chosenLy = 0;
    bool found = false;
    const auto reachable = [&](double targetSx, double targetSy) {
      const double lx = oldX + ((targetSx - seat->pointer_state.sx) / scale);
      const double ly = oldY + ((targetSy - seat->pointer_state.sy) / scale);
      if (!wlr_output_layout_contains_point(m_server->outputs().layout(), nullptr, lx, ly)) {
        return false;
      }
      wlr_surface* hitSurface = nullptr;
      double hitSx = 0;
      double hitSy = 0;
      m_server->focus().viewAt(lx, ly, &hitSurface, &hitSx, &hitSy);
      if (hitSurface != constraint->surface) {
        return false;
      }
      chosenLx = lx;
      chosenLy = ly;
      return true;
    };
    for (int i = 0; i < nboxes && !found; ++i) {
      // Pixel centers, so rounding cannot put the pointer just outside the box.
      const double left = boxes[i].x1 + 0.5;
      const double top = boxes[i].y1 + 0.5;
      const double right = boxes[i].x2 - 0.5;
      const double bottom = boxes[i].y2 - 0.5;
      // The middle can be off-screen or covered while the rest is not. Try the point nearest the pointer, then the
      // corners.
      found = reachable((left + right) / 2.0, (top + bottom) / 2.0)
          || reachable(std::clamp(seat->pointer_state.sx, left, right), std::clamp(seat->pointer_state.sy, top, bottom))
          || reachable(left, top)
          || reachable(right, top)
          || reachable(left, bottom)
          || reachable(right, bottom);
    }
    if (!found) {
      return false;
    }
    wlr_cursor_warp_closest(m_cursor, nullptr, chosenLx, chosenLy);
    forwardEffectPointer();
    m_pointerHit.valid = false;
    updatePointerOutput(false);
    const double actualSx = seat->pointer_state.sx + ((m_cursor->x - oldX) * scale);
    const double actualSy = seat->pointer_state.sy + ((m_cursor->y - oldY) * scale);
    wlr_seat_pointer_notify_motion(seat, monotonicMsec(), actualSx, actualSy);
    wlr_seat_pointer_notify_frame(seat);
    return constraintContainsPoint(constraint, actualSx, actualSy);
  }

  bool Cursor::constraintSurfaceActive() const {
    if (m_activeConstraint == nullptr || m_activeConstraint->surface == nullptr) {
      return false;
    }
    wlr_surface* root = wlr_surface_get_root_surface(m_activeConstraint->surface);
    if (const LayerSurface* layer = LayerSurface::fromSurface(root)) {
      return layer->mapped();
    }
    View* view = View::fromSurface(root);
    return view != nullptr
        && view->mapped()
        && view->onActiveWorkspace()
        && (!ruleConstraintApplies(*view) || ruleConstraintEligible(*view));
  }

  bool Cursor::refreshPointerLock() {
    if (m_activeConstraint != nullptr && !constraintSurfaceActive()) {
      clearConstraint();
    }
    return m_activeConstraint != nullptr && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED;
  }

  void Cursor::updateConstraintForSurface(wlr_surface* surface) {
    if (m_server->sessionLocked() || !isPassthrough()) {
      setActiveConstraint(nullptr);
      return;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    wlr_pointer_constraint_v1* constraint = nullptr;
    if (surface != nullptr
        && seat->pointer_state.focused_surface == surface
        && sameConstraintWindow(seat->keyboard_state.focused_surface, surface)) {
      // A pointer lock belongs to the keyboard-focused window; otherwise
      // hovering a game while a browser is focused traps the pointer in the game.
      constraint = wlr_pointer_constraints_v1_constraint_for_surface(m_server->pointerConstraints(), surface, seat);
      if (View* view = View::fromSurface(wlr_surface_get_root_surface(surface));
          view != nullptr && ruleConstraintApplies(*view) && !ruleConstraintEligible(*view)) {
        constraint = nullptr;
      }
      if (constraint != nullptr
          && !constraintContainsPoint(constraint, seat->pointer_state.sx, seat->pointer_state.sy)) {
        if (constraint != m_activeConstraint) {
          constraint = nullptr;
        } else if (constraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED && !warpIntoConstraintRegion(constraint)) {
          constraint = nullptr;
        }
      }
    }
    setActiveConstraint(constraint);
  }

  void Cursor::releaseRuleConfinement(View& view) {
    m_hoverFocusInvalidated = false;
    const char* id = view.extForeignIdentifier();
    m_ruleConfinementView = id != nullptr ? id : "";
    m_ruleConfinementGeneration = configStore().generation();
    if (m_activeConstraint != nullptr
        && View::fromSurface(wlr_surface_get_root_surface(m_activeConstraint->surface)) == &view) {
      clearConstraint();
    }
  }

  bool Cursor::ruleConstraintApplies(View& view) const {
    const char* id = view.extForeignIdentifier();
    return view.confinePointer()
        || (id != nullptr && m_ruleConfinementView == id && m_ruleConfinementGeneration == configStore().generation());
  }

  bool Cursor::ruleConstraintEligible(View& view) const {
    return view.mapped()
        && view.onActiveWorkspace()
        && !m_server->sessionLocked()
        && isPassthrough()
        && !m_server->overview()->active()
        && m_server->seat()->wlr()->drag == nullptr
        && View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface) == &view;
  }

  std::optional<wlr_box> Cursor::ruleConfinementBounds() const {
    View* view = View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface);
    if (view == nullptr || !view->confinePointer() || !ruleConstraintEligible(*view)) {
      return std::nullopt;
    }
    Output* output = view->currentOutput();
    if (output == nullptr) {
      return std::nullopt;
    }
    // Scene coordinates include workspace movement; presented size excludes decorations and shadows.
    // Match the output's scene-root clipping at shared monitor edges.
    double presentedX = 0;
    double presentedY = 0;
    if (!sceneNodePresentationCoords(&view->sceneTree()->node, &presentedX, &presentedY)) {
      return std::nullopt;
    }
    wlr_box bounds = view->presentedBox();
    bounds.x = static_cast<int>(std::lround(presentedX));
    bounds.y = static_cast<int>(std::lround(presentedY));
    const wlr_box outputBox = output->layoutBox();
    if (!wlr_box_intersection(&bounds, &bounds, &outputBox)
        || !wlr_box_contains_point(&bounds, m_cursor->x, m_cursor->y)) {
      return std::nullopt;
    }
    // An obscured window must not capture input belonging to a layer surface or another window.
    wlr_surface* surface = nullptr;
    double sx = 0;
    double sy = 0;
    if (m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy) != view) {
      return std::nullopt;
    }
    return bounds;
  }

  void Cursor::confineRuleDelta(double* dx, double* dy) {
    const auto bounds = ruleConfinementBounds();
    if (!bounds) {
      return;
    }
    pixman_region32_t region{};
    pixman_region32_init_rect(&region, bounds->x, bounds->y, bounds->width, bounds->height);
    double x = 0;
    double y = 0;
    if (wlr_region_confine(&region, m_cursor->x, m_cursor->y, m_cursor->x + *dx, m_cursor->y + *dy, &x, &y)) {
      *dx = x - m_cursor->x;
      *dy = y - m_cursor->y;
    }
    pixman_region32_fini(&region);
  }

  std::optional<Cursor::PointerPosition>
  Cursor::constraintHintPosition(const wlr_pointer_constraint_v1* constraint) const {
    if (constraint == nullptr || constraint->type != WLR_POINTER_CONSTRAINT_V1_LOCKED) {
      return std::nullopt;
    }
    if (!constraint->current.cursor_hint.enabled) {
      return std::nullopt;
    }

    const wlr_seat* seat = m_server->seat()->wlr();
    if (seat->pointer_state.focused_surface != constraint->surface) {
      return std::nullopt;
    }

    // The hint and the seat position are surface-local; the cursor moves in layout units.
    const double scale = surfaceScale(constraint->surface);
    return PointerPosition{
        m_cursor->x + (constraint->current.cursor_hint.x - seat->pointer_state.sx) / scale,
        m_cursor->y + (constraint->current.cursor_hint.y - seat->pointer_state.sy) / scale,
    };
  }

  void Cursor::warpToConstraintHint(wlr_pointer_constraint_v1* constraint) {
    if (m_lockedMotion.selectionOrigin) {
      return;
    }
    const auto hint = constraintHintPosition(constraint);
    if (!hint) {
      return;
    }
    wlr_cursor_warp(m_cursor, nullptr, hint->x, hint->y);
    forwardEffectPointer();
    // Keep wlroots' surface-local pointer state in sync with the layout
    // cursor, avoiding a synthetic jump on the next pointer rebase.
    wlr_seat_pointer_warp(
        m_server->seat()->wlr(), constraint->current.cursor_hint.x, constraint->current.cursor_hint.y
    );
  }

  void Cursor::forgetAbsoluteDevice(const wlr_input_device* device) {
    forgetSwitcherPresses(device);
    m_lockedMotion.positions.erase(device);
    if (m_lockedMotion.positions.empty()) {
      m_lockedMotion.hintBeforeRelative.reset();
    }
  }

  void Cursor::rememberHintBeforeRelativeMotion() {
    if (!m_lockedMotion.positions.empty() && !m_lockedMotion.hintBeforeRelative) {
      m_lockedMotion.hintBeforeRelative =
          constraintHintPosition(m_activeConstraint).value_or(PointerPosition{m_cursor->x, m_cursor->y});
    }
  }

  void Cursor::sendLockedAbsoluteMotion(const wlr_input_device* device, uint32_t timeMsec, double lx, double ly) {
    const auto [it, first] = m_lockedMotion.positions.try_emplace(device, PointerPosition{lx, ly});
    auto& previous = it->second;
    if (first) {
      // Only the first device starts at the client's cursor. Later devices establish a baseline
      // without consuming the pending hint for the next delta (rule/confine_pointer).
      if (m_lockedMotion.positions.size() > 1) {
        return;
      }
      previous = constraintHintPosition(m_activeConstraint).value_or(PointerPosition{m_cursor->x, m_cursor->y});
    } else if (m_lockedMotion.hintBeforeRelative) {
      // Only a changed hint tells us the client moved its cursor in response to relative input.
      const auto hint = constraintHintPosition(m_activeConstraint);
      if (hint && hint != m_lockedMotion.hintBeforeRelative) {
        previous = *hint;
      }
      m_lockedMotion.hintBeforeRelative.reset();
    }
    const double scale = surfaceScale(m_activeConstraint->surface);
    const double dx = (lx - previous.x) * scale;
    const double dy = (ly - previous.y) * scale;
    previous = {lx, ly};
    sendRelativeMotion(timeMsec, dx, dy, dx, dy);
  }

  bool Cursor::confineDelta(double* dx, double* dy) const {
    if (m_activeConstraint == nullptr) {
      return true;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    if (seat->pointer_state.focused_surface != m_activeConstraint->surface) {
      return true;
    }

    // The region is surface-local; the deltas are in layout units.
    const double scale = surfaceScale(m_activeConstraint->surface);
    double sx = seat->pointer_state.sx;
    double sy = seat->pointer_state.sy;

    pixman_region32_t* region = &m_activeConstraint->region;
    pixman_region32_t fullSurface{};
    if (pixman_region32_empty(region)) {
      // Empty region means the whole surface.
      wlr_surface* surface = m_activeConstraint->surface;
      pixman_region32_init_rect(&fullSurface, 0, 0, surface->current.width, surface->current.height);
      region = &fullSurface;
    }

    double confinedX = 0;
    double confinedY = 0;
    const bool ok = wlr_region_confine(region, sx, sy, sx + (*dx * scale), sy + (*dy * scale), &confinedX, &confinedY);
    if (region == &fullSurface) {
      pixman_region32_fini(&fullSurface);
    }
    if (!ok) {
      return false;
    }

    *dx = (confinedX - sx) / scale;
    *dy = (confinedY - sy) / scale;
    return true;
  }

  double Cursor::surfaceScale(wlr_surface* surface) const {
    const Xwayland* xwayland = m_server->xwayland();
    return xwayland != nullptr ? xwayland->surfaceScale(surface) : 1.0;
  }

  void Cursor::warpPointerForClient(
      wlr_surface* surface, wlr_seat_client* seatClient, double sx, double sy, uint32_t serial
  ) {
    wlr_seat* seat = m_server->seat()->wlr();
    // wlroots does not keep the enter serial, so this accepts any recent serial the client received from the seat.
    if (seat->pointer_state.focused_surface != surface
        || seat->pointer_state.focused_client != seatClient
        || !wlr_seat_client_validate_event_serial(seatClient, serial)) {
      return;
    }
    if (m_server->sessionLocked()
        || m_server->screenshots().selecting()
        || !isPassthrough()
        || m_server->overview()->active()
        || seat->drag != nullptr) {
      return;
    }
    if (const InputCapture* capture = m_server->inputCapture();
        capture != nullptr && (capture->capabilities() & 2U) != 0) {
      return;
    }
    // Hovering a background window must not let it pull the pointer away from the focused one. A button held on the
    // surface is the user's own interaction with it.
    const bool pinned = pointerFocusPinned();
    if (!pinned && !sameConstraintWindow(seat->keyboard_state.focused_surface, surface)) {
      return;
    }
    if (sx < 0.0 || sy < 0.0 || sx >= surface->current.width || sy >= surface->current.height) {
      return;
    }
    if (refreshPointerLock()
        || (m_activeConstraint != nullptr
            && m_activeConstraint->surface == surface
            && !constraintContainsPoint(m_activeConstraint, sx, sy))) {
      return;
    }

    // An implicit grab keeps the coordinate space of its press. Otherwise the surface may have moved under a still
    // pointer since the client last saw a position, so measure from where the pointer is on it now.
    double fromSx = seat->pointer_state.sx;
    double fromSy = seat->pointer_state.sy;
    wlr_surface* hit = nullptr;
    if (!pinned) {
      m_server->focus().viewAt(m_cursor->x, m_cursor->y, &hit, &fromSx, &fromSy);
      if (hit != surface) {
        return;
      }
    }
    const double scale = surfaceScale(surface);
    // Rounding under a fractional Xwayland scale must not put a whole coordinate just outside the surface's edge.
    const auto snap = [](double value) {
      const double whole = std::round(value);
      return std::abs(value - whole) < 1e-6 ? whole : value;
    };
    const double lx = snap(m_cursor->x + ((sx - fromSx) / scale));
    const double ly = snap(m_cursor->y + ((sy - fromSy) / scale));
    if (!wlr_output_layout_contains_point(m_server->outputs().layout(), nullptr, lx, ly)) {
      return;
    }
    if (const auto bounds = ruleConfinementBounds(); bounds && !wlr_box_contains_point(&*bounds, lx, ly)) {
      return;
    }
    if (!pinned) {
      double hitSx = 0;
      double hitSy = 0;
      m_server->focus().viewAt(lx, ly, &hit, &hitSx, &hitSy);
      if (hit != surface) {
        return;
      }
    }

    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    wlr_cursor_warp(m_cursor, nullptr, lx, ly);
    // A client must not run the user's hot corner actions, nor change which window has focus.
    processMotion(monotonicMsec(), oldX, oldY, false, false);
    wlr_seat_pointer_notify_frame(seat);
  }

} // namespace umbriel
