#include "config/store.h"
#include "input/cursor.h"
#include "input/cursor_internal.h"
#include "input/event_time.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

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

} // namespace

namespace umbriel {

  void Cursor::handleNewConstraint(wlr_pointer_constraint_v1* constraint) {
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

  void Cursor::onConstraintDestroy(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_constraintDestroy);
    self->handleConstraintDestroy();
  }

  void Cursor::handleConstraintDestroy() {
    // The client can end a lock by destroying the constraint. Apply its last
    // committed position hint before wlroots releases the constraint state.
    warpToConstraintHint(m_activeConstraint);
    wl_list_remove(&m_constraintDestroy.link);
    m_constraintDestroy.link.next = nullptr;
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
      if (m_constraintDestroy.link.next != nullptr) {
        wl_list_remove(&m_constraintDestroy.link);
        m_constraintDestroy.link.next = nullptr;
      }
      warpToConstraintHint(previous);
      wlr_pointer_constraint_v1_send_deactivated(previous);
    }

    m_activeConstraint = constraint;
    m_lockedMotion = {};
    if (constraint == nullptr) {
      return;
    }

    m_constraintDestroy.notify = onConstraintDestroy;
    wl_signal_add(&constraint->events.destroy, &m_constraintDestroy);
    wlr_pointer_constraint_v1_send_activated(constraint);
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

    wlr_pointer_constraint_v1* constraint = nullptr;
    if (surface != nullptr && sameConstraintWindow(m_server->seat()->wlr()->keyboard_state.focused_surface, surface)) {
      // A pointer lock belongs to the keyboard-focused window; otherwise
      // hovering a game while a browser is focused traps the pointer in the game.
      constraint = wlr_pointer_constraints_v1_constraint_for_surface(
          m_server->pointerConstraints(), surface, m_server->seat()->wlr()
      );
      if (View* view = View::fromSurface(wlr_surface_get_root_surface(surface));
          view != nullptr && ruleConstraintApplies(*view) && !ruleConstraintEligible(*view)) {
        constraint = nullptr;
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

  void Cursor::confineRuleDelta(double* dx, double* dy) {
    View* view = View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface);
    if (view == nullptr || !view->confinePointer() || !ruleConstraintEligible(*view)) {
      return;
    }
    Output* output = view->currentOutput();
    if (output == nullptr) {
      return;
    }
    // Scene coordinates include workspace movement; presented size excludes decorations and shadows.
    // Match the output's scene-root clipping at shared monitor edges.
    wlr_box bounds = view->presentedBox();
    if (!wlr_scene_node_coords(&view->sceneTree()->node, &bounds.x, &bounds.y)) {
      return;
    }
    const wlr_box outputBox = output->layoutBox();
    if (!wlr_box_intersection(&bounds, &bounds, &outputBox)
        || !wlr_box_contains_point(&bounds, m_cursor->x, m_cursor->y)) {
      return;
    }
    // An obscured window must not capture input belonging to a layer surface or another window.
    wlr_surface* surface = nullptr;
    double sx = 0;
    double sy = 0;
    if (m_server->viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy) != view) {
      return;
    }
    pixman_region32_t region{};
    pixman_region32_init_rect(&region, bounds.x, bounds.y, bounds.width, bounds.height);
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
    pixman_box32_t* extents = pixman_region32_extents(region);
    pixman_region32_t fullSurface{};
    if (extents->x2 - extents->x1 == 0 || extents->y2 - extents->y1 == 0) {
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
    if (surface == nullptr
        || seatClient == nullptr
        || seatClient->seat != seat
        || surface->resource == nullptr
        || wl_resource_get_client(surface->resource) != seatClient->client) {
      return;
    }
    if (!wlr_seat_client_validate_event_serial(seatClient, serial)) {
      return;
    }
    if (m_server->sessionLocked()
        || m_server->selectingRegion()
        || !isPassthrough()
        || (m_server->overview() != nullptr && m_server->overview()->active())
        || seat->drag != nullptr) {
      return;
    }
    if (const InputCapture* capture = m_server->inputCapture();
        capture != nullptr && (capture->capabilities() & 2U) != 0) {
      return;
    }
    if (refreshPointerLock()) {
      return;
    }

    // Require both pointer focus on the target surface and keyboard focus on its window so a hovered background
    // client cannot trap or pull the pointer away from the focused window.
    if (seat->pointer_state.focused_surface != surface
        || seat->pointer_state.focused_client != seatClient
        || !sameConstraintWindow(seat->keyboard_state.focused_surface, surface)) {
      return;
    }
    if (!surface->mapped
        || surface->current.width <= 0
        || surface->current.height <= 0
        || !std::isfinite(sx)
        || !std::isfinite(sy)
        || sx < 0.0
        || sy < 0.0
        || sx >= surface->current.width
        || sy >= surface->current.height) {
      return;
    }
    if (m_activeConstraint != nullptr
        && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED
        && m_activeConstraint->surface == surface
        && !pixman_region32_empty(&m_activeConstraint->region)
        && !pixman_region32_contains_point(
            &m_activeConstraint->region, static_cast<int>(std::floor(sx)), static_cast<int>(std::floor(sy)), nullptr
        )) {
      return;
    }

    const double scale = surfaceScale(surface);
    double lx = 0;
    double ly = 0;
    if (!cursor_detail::surfaceLayoutCoordinates(m_server->scene(), surface, scale, sx, sy, &lx, &ly)) {
      return;
    }
    if (!wlr_output_layout_contains_point(m_server->outputLayout(), nullptr, lx, ly)) {
      return;
    }

    if (View* view = View::fromSurface(wlr_surface_get_root_surface(surface));
        view != nullptr && view->confinePointer() && ruleConstraintEligible(*view)) {
      if (Output* output = view->currentOutput()) {
        wlr_box bounds = view->presentedBox();
        if (wlr_scene_node_coords(&view->sceneTree()->node, &bounds.x, &bounds.y)) {
          const wlr_box outputBox = output->layoutBox();
          if (!wlr_box_intersection(&bounds, &bounds, &outputBox) || !wlr_box_contains_point(&bounds, lx, ly)) {
            return;
          }
        }
      }
    }

    double targetSx = sx;
    double targetSy = sy;
    View* hitView = nullptr;
    if (!pointerFocusPinned()) {
      wlr_surface* hitSurface = nullptr;
      double hitSx = 0;
      double hitSy = 0;
      hitView = m_server->viewAt(lx, ly, &hitSurface, &hitSx, &hitSy);
      if (hitSurface != surface) {
        return;
      }
      targetSx = hitSx;
      targetSy = hitSy;
    }

    if (!wlr_cursor_warp(m_cursor, nullptr, lx, ly)) {
      return;
    }
    updateHotCorner();
    forwardEffectPointer();
    m_pointerHit.valid = false;
    updatePointerOutput(false);

    wlr_seat_pointer_notify_motion(seat, monotonicMsec(), targetSx, targetSy);
    wlr_seat_pointer_notify_frame(seat);
    updateInteractiveCursor(hitView);
  }

} // namespace umbriel
