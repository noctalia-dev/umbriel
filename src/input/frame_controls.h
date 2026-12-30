#pragma once

#include "core/session_context.h"
#include "input/input_targets.h"
#include "scene/ssd_frame_geometry.h"

#include <cstdint>
#include <optional>

namespace umbriel {

  class Bindings;
  class Cursor;
  class View;
  struct Keybind;
  struct SsdFrameHit;

  // The title bars and borders drawn around windows, as the pointer uses them: hovered and held buttons, and the title
  // bar's click actions.
  class FrameControls {
  public:
    FrameControls(Cursor& cursor, SessionContext session, InputTargets targets, Bindings& bindings)
        : m_cursor(cursor), m_session(session), m_targets(targets), m_bindings(bindings) {}

    FrameControls(const FrameControls&) = delete;
    FrameControls& operator=(const FrameControls&) = delete;

    // Whether the part is a button that would do something.
    static bool actsOnClick(const View& view, SsdFramePart part);
    void hover(const std::optional<SsdFrameHit>& hit);
    // What a press on a frame did.
    enum class Press : uint8_t {
      Missed,
      // A grab owns the button and its release.
      Grabbed,
      // The release belongs to the compositor.
      Swallowed,
    };
    Press press(uint32_t timeMsec, uint32_t button);
    // The window whose frame a press at the pointer would reach, or null.
    View* pointedWindow() const;
    // A button of a frame is held down.
    bool holdsButton() const { return m_pressed.view != nullptr; }
    // The left button was released: runs the button under it when it is the one that was pressed.
    void releaseButton();
    // Focus `target` and run a title bar gesture's action on it.
    void runTitleBarAction(View* target, const Keybind& bind);
    void forgetView(const View* view);

  private:
    struct ButtonPress {
      View* view = nullptr;
      SsdFramePart part = SsdFramePart::None;
    };

    std::optional<SsdFrameHit> reachable() const;

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    Bindings& m_bindings;
    ButtonPress m_pressed;
    View* m_hovered = nullptr;
  };

} // namespace umbriel
