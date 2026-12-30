#pragma once

#include "core/session_context.h"
#include "input/input_path.h"
#include "input/input_targets.h"

#include <cstdint>
#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_tablet;
struct wlr_tablet_manager_v2;
struct wlr_tablet_tool;
struct wlr_tablet_tool_axis_event;
struct wlr_tablet_tool_button_event;
struct wlr_tablet_tool_proximity_event;
struct wlr_tablet_tool_tip_event;
struct wlr_tablet_v2_tablet_tool;

namespace umbriel {

  class Cursor;

  // Styluses and other tablet tools, which move the cursor. A tool reaches a client through tablet-v2 when the client
  // supports it, and as a pointer otherwise or while the compositor itself uses the pointer.
  class TabletTools {
  public:
    // Announces tablet-v2.
    TabletTools(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path);
    ~TabletTools();

    TabletTools(const TabletTools&) = delete;
    TabletTools& operator=(const TabletTools&) = delete;

    wlr_tablet_manager_v2* manager() const { return m_manager; }
    // Some tool hovers over a tablet, so it, and not a resting mouse, holds the cursor in place.
    bool near() const;
    bool tipDown() const;

  private:
    struct Tool {
      TabletTools* owner = nullptr;
      wlr_tablet_tool* tool = nullptr;
      wlr_tablet_v2_tablet_tool* v2 = nullptr;
      // Deliver via wl_pointer instead of tablet-v2.
      bool emulating = false;
      bool tipDown = false;
      bool inProximity = false;
      // Last absolute position, 0..1.
      double x = 0;
      double y = 0;
      // Last tilt pair.
      double tiltX = 0;
      double tiltY = 0;
      wl_listener destroy{};
      wl_listener setCursor{};

      Tool() = default;
      Tool(const Tool&) = delete;
      Tool& operator=(const Tool&) = delete;
      ~Tool();
    };

    static void onAxis(wl_listener* listener, void* data);
    static void onProximity(wl_listener* listener, void* data);
    static void onTip(wl_listener* listener, void* data);
    static void onButton(wl_listener* listener, void* data);
    static void onToolDestroy(wl_listener* listener, void* data);
    static void onToolSetCursor(wl_listener* listener, void* data);

    void handleAxis(const wlr_tablet_tool_axis_event& event);
    void handleProximity(const wlr_tablet_tool_proximity_event& event);
    void handleTip(const wlr_tablet_tool_tip_event& event);
    void handleButton(const wlr_tablet_tool_button_event& event);
    // A tool came into use, or was put away.
    void noteUse(bool started);

    Tool* known(const wlr_tablet_tool* tool) const;
    Tool& adopt(wlr_tablet_tool* tool);
    void setEmulating(Tool& tool, bool emulating);
    void pressEmulated(const Tool& tool, uint32_t timeMsec, uint32_t button, bool pressed);
    // `axis` is null when the tool came into proximity.
    void move(uint32_t timeMsec, Tool& tool, wlr_tablet* tablet, const wlr_tablet_tool_axis_event* axis);
    // Maps the tablet to the focused window, focused output, named output, or full layout. Repeated for every event, so
    // dynamic targets reflect current focus without signal hooks.
    void mapTablet(wlr_tablet* tablet) const;

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    InputPath m_path;
    wlr_tablet_manager_v2* m_manager;
    std::vector<std::unique_ptr<Tool>> m_tools;
    wl_listener m_axis{};
    wl_listener m_proximity{};
    wl_listener m_tip{};
    wl_listener m_button{};
  };

} // namespace umbriel
