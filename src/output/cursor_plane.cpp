#include "output/cursor_plane.h"

#include "config/config.h"
#include "scene/desktop_output.h"
#include "wlr.h"

#include <utility>

namespace umbriel {

  CursorPlane::CursorPlane(const DesktopOutput& output, std::function<bool(const wlr_output*)> recorded)
      : m_output(output), m_recorded(std::move(recorded)) {}

  CursorPlane::~CursorPlane() { setSoftware(false); }

  void CursorPlane::setSoftware(bool software) {
    if (software != m_software) {
      wlr_output_lock_software_cursors(m_output.wlr(), software);
      m_software = software;
    }
  }

  void CursorPlane::applyConfig() {
    const bool software = !config().input.cursor.hardwareCursor;
    if (software == m_software) {
      return;
    }
    setSoftware(software);
    // Locking drops the plane and unlocking brings it back wherever the cursor
    // happens to be; neither is a transition a recorder should see, so discard
    // the snapshot and let the next sample re-seed it.
    m_last = {};
    m_pacing = {};
    wlr_output_schedule_frame(m_output.wlr());
  }

  void CursorPlane::forceSoftware() { setSoftware(true); }

  bool CursorPlane::sample() {
    const wlr_output_cursor* plane = m_output.wlr()->hardware_cursor;
    CursorPlaneState now{
        .valid = false,
        .enabled = plane != nullptr && plane->enabled,
        .visible = plane != nullptr && plane->visible,
        .x = plane != nullptr ? plane->x : 0,
        .y = plane != nullptr ? plane->y : 0,
        .width = plane != nullptr ? static_cast<int>(plane->width) : 0,
        .height = plane != nullptr ? static_cast<int>(plane->height) : 0,
        .hotspot_x = plane != nullptr ? plane->hotspot_x : 0,
        .hotspot_y = plane != nullptr ? plane->hotspot_y : 0,
        .image = plane != nullptr ? m_output.wlr()->cursor_front_buffer : nullptr,
    };
#ifdef UMBRIEL_HARNESS
    now = m_testSample.value_or(now);
#endif
    // Keep tracking the plane even without a recorder. A deferred move restores the old
    // sample so a capture starting before the next flip still sees both cursor boxes.
    if (!cursorPlaneAdvance(&m_last, now, &m_previous)) {
      return false;
    }
    // Past this point the transition is real, so the sweep over live capture
    // sessions is worth its cost; on a stationary cursor it never runs.
    if (!m_recorded(m_output.wlr())) {
      return cursorPlaneOnlyMoved(m_previous, now);
    }
    const CursorPlaneDamage damage = cursorPlaneDamageFor(&m_previous, &now);
    if (damage.has_leave) {
      wlr_scene_output_damage_box(m_output.sceneOutput(), &damage.leave_box);
    }
    if (damage.has_enter) {
      wlr_scene_output_damage_box(m_output.sceneOutput(), &damage.enter_box);
    }
    return false;
  }

} // namespace umbriel
