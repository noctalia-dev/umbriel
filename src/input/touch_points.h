#pragma once

#include "core/session_context.h"
#include "input/input_path.h"
#include "input/input_targets.h"

#include <cstdint>
#include <optional>
#include <wayland-server-core.h>

struct wlr_touch;
struct wlr_touch_cancel_event;
struct wlr_touch_down_event;
struct wlr_touch_motion_event;
struct wlr_touch_up_event;

namespace umbriel {

  class Cursor;

  // Fingers on a touchscreen, from their first contact to their last. Clients without touch support get one of them as
  // a held left button.
  class TouchPoints {
  public:
    TouchPoints(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path);
    ~TouchPoints();

    TouchPoints(const TouchPoints&) = delete;
    TouchPoints& operator=(const TouchPoints&) = delete;

  private:
    static void onDown(wl_listener* listener, void* data);
    static void onUp(wl_listener* listener, void* data);
    static void onMotion(wl_listener* listener, void* data);
    static void onCancel(wl_listener* listener, void* data);
    static void onFrame(wl_listener* listener, void* data);

    void handleDown(const wlr_touch_down_event& event);
    void handleUp(const wlr_touch_up_event& event);
    void handleMotion(const wlr_touch_motion_event& event);
    void handleCancel(const wlr_touch_cancel_event& event);

    // Maps the touchscreen to the output it belongs to. Repeated for every touch, so a hotplugged or reconfigured
    // output applies to the next one.
    void mapToOutput(wlr_touch* touch) const;
    bool emulates(int32_t id) const { return m_emulated && *m_emulated == id; }
    // Moves the pointer to a finger's position on the device.
    void movePointer(wlr_touch* touch, uint32_t timeMsec, double x, double y);
    void releaseEmulated(uint32_t timeMsec);

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    InputPath m_path;
    // Touch point being delivered as wl_pointer to a surface without wl_touch; its address is the button source.
    std::optional<int32_t> m_emulated;
    wl_listener m_down{};
    wl_listener m_up{};
    wl_listener m_motion{};
    wl_listener m_cancel{};
    wl_listener m_frame{};
  };

} // namespace umbriel
