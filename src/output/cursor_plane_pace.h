#pragma once

#include <cstdint>
#include <wlr/util/box.h>

namespace umbriel {

  struct CursorPlaneState {
    // Output-side only: false until the first cursorPlaneAdvance seeds the
    // snapshot. A `now` sample's valid field is never read.
    bool valid;
    bool enabled;
    bool visible;
    double x, y;
    int width, height;
    int hotspot_x, hotspot_y;
    const void* image;
  };

  struct CursorPlaneDamage {
    struct wlr_box leave_box;
    bool has_leave;
    struct wlr_box enter_box;
    bool has_enter;
  };

  // Copies `state` to `previous`, stores `now`, and reports whether the two
  // differ. The seeding call and an unchanged sample both report false. Reads no
  // compositor state, so it stays usable without the runtime.
  bool cursorPlaneAdvance(CursorPlaneState* state, CursorPlaneState now, CursorPlaneState* previous);

  // Only movement of an unchanged visible hardware cursor can ride the next content frame.
  bool cursorPlaneOnlyMoved(const CursorPlaneState& previous, const CursorPlaneState& now);

  // A single update from a slow or paused client must not stall the pointer. Only actual
  // content updates establish cadence; cursor-only flips don't count.
  class VrrCursorPacing {
  public:
    void committed(bool content, uint64_t nowMsec);
    void presented(uint64_t whenMsec);
    int delayMs(uint64_t nowMsec) const;

  private:
    uint64_t m_previousContentMsec = 0;
    uint64_t m_lastContentMsec = 0;
    bool m_contentPending = false;
  };

  // Pure: the boxes to damage for a transition cursorPlaneAdvance has already
  // reported -- the box the cursor left and the box it entered.
  CursorPlaneDamage cursorPlaneDamageFor(const CursorPlaneState* previous, const CursorPlaneState* now);

} // namespace umbriel
