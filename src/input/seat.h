#pragma once

#include <cstdint>
#include <memory>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

struct wlr_cursor_shape_manager_v1;
struct wlr_relative_pointer_manager_v1;
struct wlr_seat;
struct wlr_seat_client;

namespace umbriel {

  class Cursor;
  class FocusManager;
  class InputCapture;
  class SceneRoots;
  class SessionState;
  class ToplevelDragManager;

  // The wl_seat: what it can do, which selections it accepts, and how input that is meant for a client reaches it. Owns
  // data drags that clients start.
  class Seat {
  public:
    Seat(
        wl_display* display, const SessionState& session, FocusManager& focus, Cursor& cursor, InputCapture& capture,
        SceneRoots& roots
    );
    ~Seat();

    Seat(const Seat&) = delete;
    Seat& operator=(const Seat&) = delete;

    wlr_seat* wlr() const { return m_seat; }

    ToplevelDragManager& toplevelDrags() const { return *m_toplevelDrags; }

    void applyConfig();
    // Advertise keyboard and touch to clients when such devices exist.
    void updateCapabilities(bool hasKeyboard, bool hasTouch);
    bool cancelPointerDrag();
    void notifyPointerModifiers(bool clear = false);
    // Delivers a button with the modifiers that go with it. Returns the event's serial, 0 when no client took it.
    uint32_t sendButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    void sendRelativeMotion(uint32_t timeMsec, double dx, double dy, double unaccelDx, double unaccelDy);

  private:
    static void onRequestCursor(wl_listener* listener, void* data);
    static void onRequestSetShape(wl_listener* listener, void* data);
    static void onPointerFocusChange(wl_listener* listener, void* data);
    static void onRequestSetSelection(wl_listener* listener, void* data);
    static void onRequestSetPrimarySelection(wl_listener* listener, void* data);
    static void onRequestStartDrag(wl_listener* listener, void* data);
    static void onStartDrag(wl_listener* listener, void* data);
    static void onDragDestroy(wl_listener* listener, void* data);
    static void onDragFocus(wl_listener* listener, void* data);
    static void onDragDrop(wl_listener* listener, void* data);
    static void onDragModifierClientDestroy(wl_listener* listener, void* data);

    bool ownsPointerCursor(const wlr_seat_client* client) const;
    void handleRequestCursor(void* data);
    void handleRequestSetShape(void* data);
    void handlePointerFocusChange(void* data);
    void handleRequestSetSelection(void* data);
    void handleRequestSetPrimarySelection(void* data);
    void handleRequestStartDrag(void* data);
    void handleStartDrag(void* data);
    void handleDragDestroy();
    void handleDragFocus();
    void handleDragDrop();
    void handleDragModifierClientDestroy();
    void sendPointerModifiers(wlr_seat_client* client, bool clear);
    void updateDragModifierClient(wlr_seat_client* client);

    const SessionState& m_session;
    FocusManager& m_focus;
    Cursor& m_cursor;
    InputCapture& m_capture;
    SceneRoots& m_roots;
    std::unique_ptr<ToplevelDragManager> m_toplevelDrags;
    wlr_seat* m_seat;
    wlr_relative_pointer_manager_v1* m_relativePointerManager;
    wlr_cursor_shape_manager_v1* m_cursorShapeManager = nullptr;
    bool m_primarySelectionEnabled = true;

    wl_listener m_requestCursor{};
    wl_listener m_requestSetShape{};
    wl_listener m_pointerFocusChange{};
    wl_listener m_requestSetSelection{};
    wl_listener m_requestSetPrimarySelection{};
    wl_listener m_requestStartDrag{};
    wl_listener m_startDrag{};
    wl_listener m_dragDestroy{};
    wl_listener m_dragFocus{};
    wl_listener m_dragDrop{};
    wl_listener m_dragModifierClientDestroy{};
    wlr_seat_client* m_dragModifierClient = nullptr;
  };

} // namespace umbriel
