#include "input/pointer_focus.h"

#include "core/event_time.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/hit_rules.h"
#include "input/input_capture.h"
#include "input/window_drag.h"
#include "overview/overview.h"
#include "scene/screenshot_selection.h"
#include "wlr.h"

#include <linux/input-event-codes.h>

namespace umbriel {

  bool PointerFocus::pinned() const {
    const wlr_seat* seat = m_session.seat.seat();
    // A client drag owns the seat grab and moves its own focus, so it is not an
    // implicit grab.
    return seat->drag == nullptr
        && seat->pointer_state.button_count > 0
        && seat->pointer_state.focused_surface != nullptr;
  }

  bool PointerFocus::stale(const SurfaceHit& hit) const {
    const wlr_seat* seat = m_session.seat.seat();
    if (hit.surface != seat->pointer_state.focused_surface) {
      return true;
    }
    // Compare what the client receives, as wlroots does before sending motion.
    return hit.surface != nullptr
        && (wl_fixed_from_double(hit.sx) != wl_fixed_from_double(seat->pointer_state.sx)
            || wl_fixed_from_double(hit.sy) != wl_fixed_from_double(seat->pointer_state.sy));
  }

  void PointerFocus::set(const SurfaceHit& hit, uint32_t timeMsec) {
    if (m_path.selection.selecting()) {
      return;
    }
    // Compositor warps and refreshes run while the cursor is hidden; none of them may hand pointer focus to the
    // surface under the invisible cursor. The constrained surface is the exception: the locking client keeps its
    // focus across hides so the lock is not stranded, but a warp elsewhere still releases it.
    const wlr_pointer_constraint_v1* constraint = m_cursor.constraints().active();
    if (!m_cursor.image().visible() && (constraint == nullptr || hit.surface != constraint->surface)) {
      clear();
      return;
    }
    // A tile's edge band inside its window is the compositor's: the window neither sees the pointer there nor sets its
    // cursor over the resize arrows.
    if (hit.surface == nullptr || (!windowDragFor(m_path.bindings, BTN_LEFT) && m_cursor.tiledEdge())) {
      clear();
      return;
    }
    if (pinned()) {
      return;
    }
    wlr_seat* seat = m_session.seat.seat();
    // Drop placement can change the scene before wlroots releases its grab.
    // Retargeting then would invalidate the offer the recipient must finish.
    if (seat->drag != nullptr && seat->drag->dropped) {
      return;
    }
    if (hit.surface == seat->pointer_state.focused_surface) {
      wlr_seat_pointer_notify_motion(seat, timeMsec, hit.sx, hit.sy);
    } else {
      wlr_seat_pointer_notify_enter(seat, hit.surface, hit.sx, hit.sy);
    }
  }

  void PointerFocus::clear() {
    if (pinned()) {
      return;
    }
    wlr_seat_pointer_notify_clear_focus(m_session.seat.seat());
  }

  void PointerFocus::clearOverridingGrab() { wlr_seat_pointer_clear_focus(m_session.seat.seat()); }

  void PointerFocus::refresh() {
    if (m_session.state.stopping() || m_path.capture.capturesPointer()) {
      return;
    }
    SurfaceHit hit = m_targets.hitTest.viewAt(m_cursor.wlr()->x, m_cursor.wlr()->y);
    m_targets.focus.notePointerHover(hit.view);
    if (const Overview& overview = m_targets.desktop.overview; overview.active()
        && !m_session.state.hidden()
        && (overview.hasPointerGrab() || !overviewPassthroughLayer(hit.layer))) {
      hit.surface = nullptr;
    }
    const bool moved = !pinned() && stale(hit);
    set(hit, monotonicMsec());
    if (moved) {
      wlr_seat_pointer_notify_frame(m_session.seat.seat());
    }
  }

} // namespace umbriel
