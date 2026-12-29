#include "output/cursor_plane_pace.h"

#include <cstdint>

namespace umbriel {
  bool cursorPlaneAdvance(CursorPlaneState* state, CursorPlaneState now, CursorPlaneState* previous) {
    *previous = *state;

    const bool changed = state->valid
        && (state->enabled != now.enabled
            || state->visible != now.visible
            || state->x != now.x
            || state->y != now.y
            || state->width != now.width
            || state->height != now.height
            || state->hotspot_x != now.hotspot_x
            || state->hotspot_y != now.hotspot_y
            || state->image != now.image);
    *state = now;
    state->valid = true;

    return changed;
  }

  bool cursorPlaneOnlyMoved(const CursorPlaneState& previous, const CursorPlaneState& now) {
    return previous.valid
        && previous.enabled
        && previous.visible
        && now.enabled
        && now.visible
        && (previous.x != now.x || previous.y != now.y)
        && previous.image == now.image
        && previous.width == now.width
        && previous.height == now.height
        && previous.hotspot_x == now.hotspot_x
        && previous.hotspot_y == now.hotspot_y;
  }

  void VrrCursorPacing::committed(bool content, uint64_t nowMsec) {
    m_contentPending = content;
    if (content) {
      // The next cursor commit can overtake presentation feedback. Keep the submission
      // timestamp until the backend reports a more accurate time for this commit.
      m_previousContentMsec = m_lastContentMsec;
      m_lastContentMsec = nowMsec;
    }
  }

  void VrrCursorPacing::presented(uint64_t whenMsec) {
    if (m_contentPending && whenMsec != 0) {
      m_lastContentMsec = whenMsec;
    }
  }

  int VrrCursorPacing::delayMs(uint64_t nowMsec) const {
    // Allow some jitter around 30 FPS, but never defer motion past the 33 ms deadline.
    constexpr uint64_t maxGapMs = 40;
    constexpr uint64_t maxDelayMs = 1000 / 30;
    if (m_previousContentMsec == 0
        || m_lastContentMsec <= m_previousContentMsec
        || m_lastContentMsec - m_previousContentMsec > maxGapMs) {
      return 0;
    }
    // DRM can timestamp a flip slightly ahead of the frame handler's monotonic clock sample.
    const uint64_t elapsed = nowMsec > m_lastContentMsec ? nowMsec - m_lastContentMsec : 0;
    return elapsed < maxDelayMs ? static_cast<int>(maxDelayMs - elapsed) : 0;
  }

  CursorPlaneDamage cursorPlaneDamageFor(const CursorPlaneState* previous, const CursorPlaneState* now) {
    CursorPlaneDamage result{};

    // The leave box must come from the previous sample: wlroots has already
    // marked the cursor invisible by the time the move is observed.
    if (previous->enabled && previous->visible && previous->width > 0 && previous->height > 0) {
      result.has_leave = true;
      result.leave_box = wlr_box{
          .x = static_cast<int32_t>(previous->x - previous->hotspot_x),
          .y = static_cast<int32_t>(previous->y - previous->hotspot_y),
          .width = static_cast<int32_t>(previous->width),
          .height = static_cast<int32_t>(previous->height),
      };
    }

    if (now->enabled && now->visible && now->width > 0 && now->height > 0) {
      result.has_enter = true;
      result.enter_box = wlr_box{
          .x = static_cast<int32_t>(now->x - now->hotspot_x),
          .y = static_cast<int32_t>(now->y - now->hotspot_y),
          .width = static_cast<int32_t>(now->width),
          .height = static_cast<int32_t>(now->height),
      };
    }

    return result;
  }
} // namespace umbriel
