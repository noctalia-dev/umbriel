#pragma once

#include "core/session_context.h"
#include "input/input_path.h"
#include "input/input_targets.h"
#include "input/pointer_grab.h"
#include "input/window_drag.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>
#include <wayland-server-protocol.h>

namespace umbriel {

  class Cursor;
  class View;
  struct SurfaceHit;

  // Decides who a button press belongs to, and sends its release the same way: overlays, binds, a running grab, the
  // overview, a window's frame or tab bar, or the client under the pointer.
  class PointerButtons {
  public:
    struct Hooks {
      // A press can take down an overlay of the compositor's own. Returns true when that is all it does. Overlays stay
      // for a screenshot bind.
      std::function<bool(double lx, double ly, bool screenshotBind)> dismissOverlays;
      // Returns whether the cheatsheet was up.
      std::function<bool()> hideCheatsheet;
    };

    PointerButtons(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path, Hooks hooks);

    PointerButtons(const PointerButtons&) = delete;
    PointerButtons& operator=(const PointerButtons&) = delete;

    // `source` identifies the device, tool or touch point, so a release finds its own press.
    void handle(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    // A release that an input capture took.
    void forgetRelease(const void* source, uint32_t button);
    void forgetSource(const void* source);
    void forgetView(const View* view);
    // A press the window switcher took is still held.
    bool switcherHeld() const { return !m_switcherPresses.empty(); }

  private:
    void dispatch(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    // Stages of dispatch, in order. A bool stage returns true when it handled the event and dispatch stops.
    bool pressMouseBind(const void* source, uint32_t button);
    bool duringDataDrag(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    bool inOverview(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    void release(uint32_t timeMsec, uint32_t button);
    bool pressTabBar(uint32_t button, std::optional<WindowDrag> drag, const SurfaceHit& target);
    bool pressWindowDrag(uint32_t timeMsec, uint32_t button, WindowDrag drag, View* view);
    bool pressTiledEdge(uint32_t timeMsec, uint32_t button);
    void deliverPress(uint32_t timeMsec, uint32_t button, const SurfaceHit& target);
    // The release of this press reaches nobody, even if the grab that took it ended first.
    void swallow(uint32_t button) { m_swallowed.push_back(button); }

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    InputPath m_path;
    Hooks m_hooks;
    std::vector<uint32_t> m_swallowed;
    // A switcher press can outlive the switcher. Keep its release away from selectors (overview/window_switcher).
    std::vector<std::pair<const void*, uint32_t>> m_switcherPresses;
    PointerClick m_lastTiledEdgeClick;
  };

} // namespace umbriel
