#include "config/store.h"
#include "core/event_time.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "input/pointer_constraints.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/presentation_coords.h"
#include "scene/screenshot_selection.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <cmath>
#include <utility>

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

  PointerConstraints::PointerConstraints(Server& server, Cursor& cursor) : m_server(&server), m_cursor(cursor) {}

  PointerConstraints::~PointerConstraints() {
    if (m_updateIdle != nullptr) {
      wl_event_source_remove(m_updateIdle);
    }
    for (const auto& [_, watch] : m_watches) {
      wl_list_remove(&watch->setRegion.link);
      wl_list_remove(&watch->destroy.link);
    }
  }

  bool PointerConstraints::allows(const wlr_surface* surface, double sx, double sy) const {
    return m_active == nullptr || m_active->surface != surface || constraintContainsPoint(m_active, sx, sy);
  }

  void PointerConstraints::releaseRule(View& view) {
    const char* id = view.extForeignIdentifier();
    m_releasedRuleView = id != nullptr ? id : "";
    m_releasedRuleGeneration = configStore().generation();
    if (m_active != nullptr && View::fromSurface(wlr_surface_get_root_surface(m_active->surface)) == &view) {
      clear();
    }
  }

  void PointerConstraints::forgetDevice(const wlr_input_device* device) {
    m_lockedMotion.positions.erase(device);
    if (m_lockedMotion.positions.empty()) {
      m_lockedMotion.hintBeforeRelative.reset();
    }
  }

  bool PointerConstraints::beginSelection() {
    if (m_active == nullptr) {
      return false;
    }
    m_lockedMotion.selectionOrigin = PointerPosition{m_cursor.wlr()->x, m_cursor.wlr()->y};
    return true;
  }

  void PointerConstraints::selectionMotion(const wlr_input_device* device, double lx, double ly) {
    if (m_lockedMotion.selectionOrigin) {
      // Resume relative input from the device's last sample, without replaying the selection drag.
      m_lockedMotion.positions[device] = {lx, ly};
      m_lockedMotion.hintBeforeRelative.reset();
    }
  }

  void PointerConstraints::endSelection() {
    if (const auto origin = std::exchange(m_lockedMotion.selectionOrigin, std::nullopt)) {
      wlr_cursor_warp_closest(m_cursor.wlr(), nullptr, origin->x, origin->y);
    }
  }

  void PointerConstraints::add(wlr_pointer_constraint_v1* constraint) {
    auto watch = std::make_unique<Watch>(Watch{
        .owner = this,
        .constraint = constraint,
    });
    watch->setRegion.notify = onSetRegion;
    wl_signal_add(&constraint->events.set_region, &watch->setRegion);
    watch->destroy.notify = onDestroy;
    wl_signal_add(&constraint->events.destroy, &watch->destroy);
    m_watches.emplace(constraint, std::move(watch));
    wlr_surface* focused = m_server->seat()->wlr()->pointer_state.focused_surface;
    if (focused != nullptr && focused == constraint->surface) {
      update(focused);
    }
  }

  void PointerConstraints::clear() { setActive(nullptr); }

  void PointerConstraints::refresh() {
    // Re-evaluate instead of only clearing: a lock request that arrived while
    // another window was focused must activate when its own window takes focus,
    // and a lock held by the old window must release at the same moment.
    update(m_server->seat()->wlr()->pointer_state.focused_surface);
  }

  void PointerConstraints::onSetRegion(wl_listener* listener, void* /*data*/) {
    Watch* watch;
    watch = wl_container_of(listener, watch, setRegion);
    // wlroots also emits this when a resize changes the input region. The seat position is stale until the window
    // settles, and refreshPointerContents() then checks the constraint. Pinned by input/pointer_constraint_region.
    if ((watch->constraint->current.committed & WLR_POINTER_CONSTRAINT_V1_STATE_REGION) == 0) {
      return;
    }
    // wlroots emits this from inside the surface commit. Deactivating a oneshot constraint destroys it, which must not
    // happen during its own signal, and the scene has not seen the commit yet.
    watch->owner->scheduleUpdate();
  }

  void PointerConstraints::onDestroy(wl_listener* listener, void* /*data*/) {
    Watch* watch;
    watch = wl_container_of(listener, watch, destroy);
    watch->owner->handleDestroy(watch);
  }

  void PointerConstraints::handleDestroy(Watch* watch) {
    wlr_pointer_constraint_v1* constraint = watch->constraint;
    wl_list_remove(&watch->setRegion.link);
    wl_list_remove(&watch->destroy.link);
    if (m_active == constraint) {
      // The client can end a lock by destroying the constraint. Apply its last
      // committed position hint before wlroots releases the constraint state.
      warpToHint(constraint);
      m_active = nullptr;
      m_lockedMotion = {};
      // Cursor visibility belongs to the focused client and remains valid across
      // pointer-constraint transitions. Focus loss restores the theme cursor.
    }
    m_watches.erase(constraint);
  }

  void PointerConstraints::scheduleUpdate() {
    if (m_updateIdle == nullptr) {
      m_updateIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_server->display()), onUpdateIdle, this);
    }
  }

  void PointerConstraints::onUpdateIdle(void* data) {
    auto* self = static_cast<PointerConstraints*>(data);
    self->m_updateIdle = nullptr;
    self->update(self->m_server->seat()->wlr()->pointer_state.focused_surface);
  }

  void PointerConstraints::setActive(wlr_pointer_constraint_v1* constraint) {
    if (m_active == constraint) {
      return;
    }

    if (m_active != nullptr) {
      wlr_pointer_constraint_v1* previous = m_active;
      m_active = nullptr;
      warpToHint(previous);
      wlr_pointer_constraint_v1_send_deactivated(previous);
    }

    m_active = constraint;
    m_lockedMotion = {};
    if (constraint == nullptr) {
      return;
    }

    wlr_pointer_constraint_v1_send_activated(constraint);
  }

  bool PointerConstraints::warpIntoRegion(wlr_pointer_constraint_v1* constraint) {
    if (m_lockedMotion.selectionOrigin) {
      // A screenshot selection borrows the cursor and covers the surface. updateRegionCursor() checks the region again
      // once it returns the cursor. Pinned by input/pointer_constraint_region.
      return true;
    }
    wlr_seat* seat = m_server->seat()->wlr();
    int nboxes = 0;
    const pixman_box32_t* boxes = pixman_region32_rectangles(&constraint->region, &nboxes);
    const double scale = m_cursor.surfaceScale(constraint->surface);
    const double oldX = m_cursor.wlr()->x;
    const double oldY = m_cursor.wlr()->y;
    double chosenLx = 0;
    double chosenLy = 0;
    bool found = false;
    const auto reachable = [&](double targetSx, double targetSy) {
      const double lx = oldX + ((targetSx - seat->pointer_state.sx) / scale);
      const double ly = oldY + ((targetSy - seat->pointer_state.sy) / scale);
      if (!wlr_output_layout_contains_point(m_server->desktopOutputs().layout(), nullptr, lx, ly)) {
        return false;
      }
      if (m_server->hitTest().viewAt(lx, ly).surface != constraint->surface) {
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
    wlr_cursor_warp_closest(m_cursor.wlr(), nullptr, chosenLx, chosenLy);
    m_cursor.noteWarp();
    const double actualSx = seat->pointer_state.sx + ((m_cursor.wlr()->x - oldX) * scale);
    const double actualSy = seat->pointer_state.sy + ((m_cursor.wlr()->y - oldY) * scale);
    wlr_seat_pointer_notify_motion(seat, monotonicMsec(), actualSx, actualSy);
    wlr_seat_pointer_notify_frame(seat);
    return constraintContainsPoint(constraint, actualSx, actualSy);
  }

  bool PointerConstraints::surfaceActive() const {
    if (m_active == nullptr || m_active->surface == nullptr) {
      return false;
    }
    wlr_surface* root = wlr_surface_get_root_surface(m_active->surface);
    if (const LayerSurface* layer = LayerSurface::fromSurface(root)) {
      return layer->mapped();
    }
    View* view = View::fromSurface(root);
    return view != nullptr
        && view->mapped()
        && view->onActiveWorkspace()
        && (!ruleApplies(*view) || ruleEligible(*view));
  }

  bool PointerConstraints::refreshLock() {
    if (m_active != nullptr && !surfaceActive()) {
      clear();
    }
    return m_active != nullptr && m_active->type == WLR_POINTER_CONSTRAINT_V1_LOCKED;
  }

  void PointerConstraints::update(wlr_surface* surface) {
    if (m_server->sessionState().hidden() || !m_cursor.grab().isPassthrough()) {
      setActive(nullptr);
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
          view != nullptr && ruleApplies(*view) && !ruleEligible(*view)) {
        constraint = nullptr;
      }
      if (constraint != nullptr
          && !constraintContainsPoint(constraint, seat->pointer_state.sx, seat->pointer_state.sy)) {
        if (constraint != m_active) {
          constraint = nullptr;
        } else if (constraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED && !warpIntoRegion(constraint)) {
          constraint = nullptr;
        }
      }
    }
    setActive(constraint);
  }

  bool PointerConstraints::ruleApplies(View& view) const {
    const char* id = view.extForeignIdentifier();
    return view.confinePointer()
        || (id != nullptr && m_releasedRuleView == id && m_releasedRuleGeneration == configStore().generation());
  }

  bool PointerConstraints::ruleEligible(View& view) const {
    return view.mapped()
        && view.onActiveWorkspace()
        && !m_server->sessionState().hidden()
        && m_cursor.grab().isPassthrough()
        && !m_server->overview()->active()
        && m_server->seat()->wlr()->drag == nullptr
        && View::fromSurface(m_server->seatFocus().surface()) == &view;
  }

  std::optional<wlr_box> PointerConstraints::ruleBounds() const {
    View* view = View::fromSurface(m_server->seatFocus().surface());
    if (view == nullptr || !view->confinePointer() || !ruleEligible(*view)) {
      return std::nullopt;
    }
    DesktopOutput* output = view->currentOutput();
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
        || !wlr_box_contains_point(&bounds, m_cursor.wlr()->x, m_cursor.wlr()->y)) {
      return std::nullopt;
    }
    // An obscured window must not capture input belonging to a layer surface or another window.
    if (m_server->hitTest().viewAt(m_cursor.wlr()->x, m_cursor.wlr()->y).view != view) {
      return std::nullopt;
    }
    return bounds;
  }

  void PointerConstraints::confineToRule(double* dx, double* dy) {
    const auto bounds = ruleBounds();
    if (!bounds) {
      return;
    }
    pixman_region32_t region{};
    pixman_region32_init_rect(&region, bounds->x, bounds->y, bounds->width, bounds->height);
    double x = 0;
    double y = 0;
    if (wlr_region_confine(
            &region, m_cursor.wlr()->x, m_cursor.wlr()->y, m_cursor.wlr()->x + *dx, m_cursor.wlr()->y + *dy, &x, &y
        )) {
      *dx = x - m_cursor.wlr()->x;
      *dy = y - m_cursor.wlr()->y;
    }
    pixman_region32_fini(&region);
  }

  std::optional<PointerConstraints::PointerPosition>
  PointerConstraints::hintPosition(const wlr_pointer_constraint_v1* constraint) const {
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
    const double scale = m_cursor.surfaceScale(constraint->surface);
    return PointerPosition{
        m_cursor.wlr()->x + (constraint->current.cursor_hint.x - seat->pointer_state.sx) / scale,
        m_cursor.wlr()->y + (constraint->current.cursor_hint.y - seat->pointer_state.sy) / scale,
    };
  }

  void PointerConstraints::warpToHint(wlr_pointer_constraint_v1* constraint) {
    if (m_lockedMotion.selectionOrigin) {
      return;
    }
    const auto hint = hintPosition(constraint);
    if (!hint) {
      return;
    }
    wlr_cursor_warp(m_cursor.wlr(), nullptr, hint->x, hint->y);
    m_cursor.forwardEffectPointer();
    // Keep wlroots' surface-local pointer state in sync with the layout
    // cursor, avoiding a synthetic jump on the next pointer rebase.
    wlr_seat_pointer_warp(
        m_server->seat()->wlr(), constraint->current.cursor_hint.x, constraint->current.cursor_hint.y
    );
  }

  void PointerConstraints::noteRelativeMotion() {
    if (!m_lockedMotion.positions.empty() && !m_lockedMotion.hintBeforeRelative) {
      m_lockedMotion.hintBeforeRelative =
          hintPosition(m_active).value_or(PointerPosition{m_cursor.wlr()->x, m_cursor.wlr()->y});
    }
  }

  void
  PointerConstraints::lockedAbsoluteMotion(const wlr_input_device* device, uint32_t timeMsec, double lx, double ly) {
    const auto [it, first] = m_lockedMotion.positions.try_emplace(device, PointerPosition{lx, ly});
    auto& previous = it->second;
    if (first) {
      // Only the first device starts at the client's cursor. Later devices establish a baseline
      // without consuming the pending hint for the next delta (rule/confine_pointer).
      if (m_lockedMotion.positions.size() > 1) {
        return;
      }
      previous = hintPosition(m_active).value_or(PointerPosition{m_cursor.wlr()->x, m_cursor.wlr()->y});
    } else if (m_lockedMotion.hintBeforeRelative) {
      // Only a changed hint tells us the client moved its cursor in response to relative input.
      const auto hint = hintPosition(m_active);
      if (hint && hint != m_lockedMotion.hintBeforeRelative) {
        previous = *hint;
      }
      m_lockedMotion.hintBeforeRelative.reset();
    }
    const double scale = m_cursor.surfaceScale(m_active->surface);
    const double dx = (lx - previous.x) * scale;
    const double dy = (ly - previous.y) * scale;
    previous = {lx, ly};
    m_cursor.sendRelativeMotion(timeMsec, dx, dy, dx, dy);
  }

  bool PointerConstraints::confine(double* dx, double* dy) const {
    if (m_active == nullptr || m_active->type != WLR_POINTER_CONSTRAINT_V1_CONFINED) {
      return true;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    if (seat->pointer_state.focused_surface != m_active->surface) {
      return true;
    }

    // The region is surface-local; the deltas are in layout units.
    const double scale = m_cursor.surfaceScale(m_active->surface);
    double sx = seat->pointer_state.sx;
    double sy = seat->pointer_state.sy;

    pixman_region32_t* region = &m_active->region;
    pixman_region32_t fullSurface{};
    if (pixman_region32_empty(region)) {
      // Empty region means the whole surface.
      wlr_surface* surface = m_active->surface;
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

  void Cursor::forgetAbsoluteDevice(const wlr_input_device* device) {
    forgetSwitcherPresses(device);
    m_constraints.forgetDevice(device);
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
    if (m_server->sessionState().hidden()
        || m_server->screenshotSelection().selecting()
        || !m_grab.isPassthrough()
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
    if (m_constraints.refreshLock() || !m_constraints.allows(surface, sx, sy)) {
      return;
    }

    // An implicit grab keeps the coordinate space of its press. Otherwise the surface may have moved under a still
    // pointer since the client last saw a position, so measure from where the pointer is on it now.
    double fromSx = seat->pointer_state.sx;
    double fromSy = seat->pointer_state.sy;
    if (!pinned) {
      const SurfaceHit hit = m_server->hitTest().viewAt(m_cursor->x, m_cursor->y);
      if (hit.surface != surface) {
        return;
      }
      fromSx = hit.sx;
      fromSy = hit.sy;
    }
    const double scale = surfaceScale(surface);
    // Rounding under a fractional Xwayland scale must not put a whole coordinate just outside the surface's edge.
    const auto snap = [](double value) {
      const double whole = std::round(value);
      return std::abs(value - whole) < 1e-6 ? whole : value;
    };
    const double lx = snap(m_cursor->x + ((sx - fromSx) / scale));
    const double ly = snap(m_cursor->y + ((sy - fromSy) / scale));
    if (!wlr_output_layout_contains_point(m_server->desktopOutputs().layout(), nullptr, lx, ly)) {
      return;
    }
    if (const auto bounds = m_constraints.ruleBounds(); bounds && !wlr_box_contains_point(&*bounds, lx, ly)) {
      return;
    }
    if (!pinned && m_server->hitTest().viewAt(lx, ly).surface != surface) {
      return;
    }

    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    wlr_cursor_warp(m_cursor, nullptr, lx, ly);
    // A client must not run the user's hot corner actions, nor change which window has focus.
    processMotion(monotonicMsec(), oldX, oldY, false, false);
    wlr_seat_pointer_notify_frame(seat);
  }

  void Cursor::releaseRuleConfinement(View& view) {
    m_hoverFocusInvalidated = false;
    m_constraints.releaseRule(view);
  }

  void Cursor::noteWarp() {
    forwardEffectPointer();
    m_pointerHit.valid = false;
    updatePointerOutput(false);
  }

} // namespace umbriel
