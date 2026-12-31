#include "input/seat.h"

#include "config/config.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "input/toplevel_drag.h"
#include "scene/scene_roots.h"
#include "view/view.h"
#include "wlr.h"

namespace {
  wlr_drag* pointerDrag(wlr_seat* seat) {
    wlr_drag* drag = seat->drag;
    return drag != nullptr
            && drag->started
            && !drag->dropped
            && !drag->cancelling
            && drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER
        ? drag
        : nullptr;
  }
} // namespace

namespace umbriel {

  Seat::Seat(
      wl_display* display, const SessionState& session, FocusManager& focus, Cursor& cursor, InputCapture& capture,
      SceneRoots& roots
  )
      : m_session(session), m_focus(focus), m_cursor(cursor), m_capture(capture), m_roots(roots),
        m_seat(wlr_seat_create(display, "seat0")),
        m_relativePointerManager(wlr_relative_pointer_manager_v1_create(display)),
        m_primarySelectionEnabled(config().input.middleClickPaste) {
    m_cursorShapeManager = wlr_cursor_shape_manager_v1_create(display, 2);
    m_requestSetShape.notify = onRequestSetShape;
    wl_signal_add(&m_cursorShapeManager->events.request_set_shape, &m_requestSetShape);

    m_requestCursor.notify = onRequestCursor;
    wl_signal_add(&m_seat->events.request_set_cursor, &m_requestCursor);

    m_pointerFocusChange.notify = onPointerFocusChange;
    wl_signal_add(&m_seat->pointer_state.events.focus_change, &m_pointerFocusChange);

    m_requestSetSelection.notify = onRequestSetSelection;
    wl_signal_add(&m_seat->events.request_set_selection, &m_requestSetSelection);

    m_requestSetPrimarySelection.notify = onRequestSetPrimarySelection;
    wl_signal_add(&m_seat->events.request_set_primary_selection, &m_requestSetPrimarySelection);

    m_requestStartDrag.notify = onRequestStartDrag;
    wl_signal_add(&m_seat->events.request_start_drag, &m_requestStartDrag);

    m_startDrag.notify = onStartDrag;
    wl_signal_add(&m_seat->events.start_drag, &m_startDrag);
    m_toplevelDrags = std::make_unique<ToplevelDragManager>(m_seat, session, cursor);
  }

  Seat::~Seat() {
    m_toplevelDrags.reset();
    for (auto* listener : {&m_dragFocus, &m_dragDrop, &m_dragModifierClientDestroy}) {
      if (listener->link.next != nullptr) {
        wl_list_remove(&listener->link);
      }
    }
    wl_list_remove(&m_requestCursor.link);
    wl_list_remove(&m_requestSetShape.link);
    wl_list_remove(&m_pointerFocusChange.link);
    wl_list_remove(&m_requestSetSelection.link);
    wl_list_remove(&m_requestSetPrimarySelection.link);
    wl_list_remove(&m_requestStartDrag.link);
    wl_list_remove(&m_startDrag.link);
    if (m_dragDestroy.link.next != nullptr) {
      wl_list_remove(&m_dragDestroy.link);
    }
  }

  void Seat::onDragFocus(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragFocus);
    self->handleDragFocus();
  }

  void Seat::onDragDrop(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragDrop);
    self->handleDragDrop();
  }

  void Seat::onDragModifierClientDestroy(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragModifierClientDestroy);
    self->handleDragModifierClientDestroy();
  }

  void Seat::handleDragFocus() {
    const auto* drag = pointerDrag(m_seat);
    updateDragModifierClient(drag != nullptr ? drag->focus_client : nullptr);
    notifyPointerModifiers();
  }

  void Seat::handleDragDrop() {
    updateDragModifierClient(nullptr);
    if (m_toplevelDrags->active()) {
      return;
    }
    // wlroots emits drop only for an accepted offer; the focus may be a subsurface of the target window. The drop
    // focus, not hover policy, decides which window gets the keyboard.
    if (View* target = View::fromSurface(wlr_surface_get_root_surface(m_seat->drag->focus))) {
      m_focus.focusView(target, FocusReason::DragDrop);
    }
  }

  void Seat::handleDragModifierClientDestroy() {
    wl_list_remove(&m_dragModifierClientDestroy.link);
    m_dragModifierClientDestroy.link = {};
    m_dragModifierClient = nullptr;
  }

  void Seat::updateDragModifierClient(wlr_seat_client* client) {
    if (m_dragModifierClient == client) {
      return;
    }
    if (m_dragModifierClient != nullptr) {
      wl_list_remove(&m_dragModifierClientDestroy.link);
      m_dragModifierClientDestroy.link = {};
      sendPointerModifiers(m_dragModifierClient, true);
    }
    m_dragModifierClient = client;
    if (client != nullptr) {
      m_dragModifierClientDestroy.notify = onDragModifierClientDestroy;
      wl_signal_add(&client->events.destroy, &m_dragModifierClientDestroy);
    }
  }

  void Seat::applyConfig() {
    const bool enabled = config().input.middleClickPaste;
    if (enabled == m_primarySelectionEnabled) {
      return;
    }

    m_primarySelectionEnabled = enabled;
    if (!enabled && m_seat->primary_selection_source != nullptr) {
      wlr_seat_set_primary_selection(m_seat, nullptr, wl_display_next_serial(m_seat->display));
    }
  }

  void Seat::updateCapabilities(bool hasKeyboard, bool hasTouch) {
    uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
    if (hasKeyboard) {
      caps |= WL_SEAT_CAPABILITY_KEYBOARD;
    }
    if (hasTouch) {
      caps |= WL_SEAT_CAPABILITY_TOUCH;
    }
    wlr_seat_set_capabilities(m_seat, caps);
  }

  void Seat::onRequestCursor(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestCursor);
    self->handleRequestCursor(data);
  }

  void Seat::onRequestSetShape(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestSetShape);
    self->handleRequestSetShape(data);
  }

  void Seat::onPointerFocusChange(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_pointerFocusChange);
    self->handlePointerFocusChange(data);
  }

  void Seat::onRequestSetSelection(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestSetSelection);
    self->handleRequestSetSelection(data);
  }

  void Seat::onRequestSetPrimarySelection(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestSetPrimarySelection);
    self->handleRequestSetPrimarySelection(data);
  }

  void Seat::onRequestStartDrag(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_requestStartDrag);
    self->handleRequestStartDrag(data);
  }

  void Seat::onStartDrag(wl_listener* listener, void* data) {
    Seat* self = wl_container_of(listener, self, m_startDrag);
    self->handleStartDrag(data);
  }

  void Seat::onDragDestroy(wl_listener* listener, void* /*data*/) {
    Seat* self = wl_container_of(listener, self, m_dragDestroy);
    self->handleDragDestroy();
  }

  bool Seat::ownsPointerCursor(const wlr_seat_client* client) const {
    if (client == nullptr) {
      return false;
    }
    if (m_seat->pointer_state.focused_client == client) {
      return true;
    }
    // A native pointer drag clears ordinary pointer focus.
    const auto* drag = m_seat->drag;
    return drag != nullptr
        && drag->started
        && !drag->dropped
        && !drag->cancelling
        && drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER
        && drag->seat_client == client;
  }

  void Seat::handleRequestCursor(void* data) {
    auto* event = static_cast<wlr_seat_pointer_request_set_cursor_event*>(data);
    // Recorded even while the compositor owns the cursor, so ending that
    // override replays the client's cursor instead of making it resend one.
    if (ownsPointerCursor(event->seat_client)) {
      m_cursor.image().client().setSurface(
          event->surface, event->hotspot_x, event->hotspot_y, event->seat_client->client
      );
    }
  }

  void Seat::handleRequestSetShape(void* data) {
    auto* event = static_cast<wlr_cursor_shape_manager_v1_request_set_shape_event*>(data);
    bool pointer = false;
    if (event->device_type == WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_POINTER) {
      if (!ownsPointerCursor(event->seat_client)) {
        return;
      }
      pointer = true;
    } else if (event->device_type == WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_TABLET_TOOL) {
      // The tool's focused surface is the acceptance check; there is no
      // pointer-focus client for a tablet cursor.
      if (event->tablet_tool == nullptr
          || event->tablet_tool->focused_surface == nullptr
          || wl_resource_get_client(event->tablet_tool->focused_surface->resource) != event->seat_client->client) {
        return;
      }
    } else {
      return;
    }

    const char* name = wlr_cursor_shape_v1_name(event->shape);
    if (name == nullptr) {
      return;
    }
    if (pointer) {
      m_cursor.image().client().setShape(name, event->seat_client->client);
    } else if (!m_cursor.image().overridden()) {
      m_cursor.image().setNamed(name);
    }
  }

  void Seat::handlePointerFocusChange(void* data) {
    auto* event = static_cast<wlr_seat_pointer_focus_change_event*>(data);
    if (event->old_surface != nullptr) {
      wlr_seat_client* oldClient =
          wlr_seat_client_for_wl_client(m_seat, wl_resource_get_client(event->old_surface->resource));
      if (oldClient != m_seat->pointer_state.focused_client) {
        sendPointerModifiers(oldClient, true);
      }
    }
    notifyPointerModifiers();
    m_cursor.image().client().pointerFocusChanged(event->new_surface);
  }

  void Seat::notifyPointerModifiers(bool clear) {
    // Data drags clear ordinary pointer focus. Their current destination still
    // needs modifiers, without receiving keyboard focus or key events.
    const auto* drag = pointerDrag(m_seat);
    wlr_seat_client* client = drag != nullptr ? drag->focus_client : m_seat->pointer_state.focused_client;
    if (!clear && m_session.hidden()) {
      wlr_surface* surface = drag != nullptr ? drag->focus : m_seat->pointer_state.focused_surface;
      if (surface == nullptr || wlr_session_lock_surface_v1_try_from_wlr_surface(surface) == nullptr) {
        return;
      }
    }
    sendPointerModifiers(client, clear);
  }

  uint32_t Seat::sendButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    notifyPointerModifiers();
    return wlr_seat_pointer_notify_button(m_seat, timeMsec, button, state);
  }

  void Seat::sendRelativeMotion(uint32_t timeMsec, double dx, double dy, double unaccelDx, double unaccelDy) {
    wlr_relative_pointer_manager_v1_send_relative_motion(
        m_relativePointerManager, m_seat, static_cast<uint64_t>(timeMsec) * 1000, dx, dy, unaccelDx, unaccelDy
    );
  }

  void Seat::sendPointerModifiers(wlr_seat_client* client, bool clear) {
    const bool capturing = m_capture.capturesKeyboard();
    if (capturing && !clear) {
      return;
    }
    wlr_keyboard* keyboard = wlr_seat_get_keyboard(m_seat);
    if (client == nullptr
        || (client == m_seat->keyboard_state.focused_client && (clear || pointerDrag(m_seat) == nullptr))
        || (!clear && (keyboard == nullptr || keyboard->keymap == nullptr))) {
      return;
    }
    // wl_keyboard.modifiers explicitly permits delivery without keyboard focus
    // to associate modifiers with pointer focus. Use the active keymap's XKB
    // masks (not WLR_MODIFIER_*), retaining locks and layout when leaving.
    // A reset must work after keyboard removal, and a lock-time leave must
    // not expose lock/layout state to the old normal client.
    wlr_keyboard_modifiers modifiers{};
    if (keyboard != nullptr && keyboard->keymap != nullptr && !capturing && !(clear && m_session.hidden())) {
      modifiers = keyboard->modifiers;
    }
    const uint32_t serial = wlr_seat_client_next_serial(client);
    wl_resource* resource = nullptr;
    wl_resource_for_each(resource, &client->keyboards) {
      // A keyboard resource can outlive the seat's keyboard capability.
      if (wl_resource_get_user_data(resource) != nullptr) {
        wl_keyboard_send_modifiers(
            resource, serial, clear ? 0 : modifiers.depressed, clear ? 0 : modifiers.latched, modifiers.locked,
            modifiers.group
        );
      }
    }
  }

  void Seat::handleRequestSetSelection(void* data) {
    auto* event = static_cast<wlr_seat_request_set_selection_event*>(data);
    if (!m_toplevelDrags->rejectSelection(event->source)) {
      wlr_seat_set_selection(m_seat, event->source, event->serial);
    }
  }

  void Seat::handleRequestSetPrimarySelection(void* data) {
    auto* event = static_cast<wlr_seat_request_set_primary_selection_event*>(data);
    if (!m_primarySelectionEnabled) {
      return;
    }
    wlr_seat_set_primary_selection(m_seat, event->source, event->serial);
  }

  void Seat::handleRequestStartDrag(void* data) {
    auto* event = static_cast<wlr_seat_request_start_drag_event*>(data);
    if (wlr_seat_validate_pointer_grab_serial(m_seat, event->origin, event->serial)) {
      wlr_seat_start_pointer_drag(m_seat, event->drag, event->serial);
      return;
    }
    wlr_data_source_destroy(event->drag->source);
  }

  bool Seat::cancelPointerDrag() {
    wlr_drag* drag = pointerDrag(m_seat);
    if (drag == nullptr || m_session.hidden()) {
      return false;
    }

    // Stop carrying a window before drag destruction can place it (drag/toplevel_drag_lifecycle).
    m_cursor.grab().finishToplevelDrag(false);
    if (drag->source != nullptr) {
      // Destroying the source sends cancelled and ends both grabs.
      wlr_data_source_destroy(drag->source);
    } else {
      wlr_seat_pointer_end_grab(m_seat);
    }
    return true;
  }

  void Seat::handleStartDrag(void* data) {
    auto* drag = static_cast<wlr_drag*>(data);
    updateDragModifierClient(nullptr);
    for (auto* listener : {&m_dragFocus, &m_dragDrop}) {
      if (listener->link.next != nullptr) {
        wl_list_remove(&listener->link);
        listener->link = {};
      }
    }
    if (m_dragDestroy.link.next != nullptr) {
      wl_list_remove(&m_dragDestroy.link);
    }
    m_dragDestroy.notify = onDragDestroy;
    wl_signal_add(&drag->events.destroy, &m_dragDestroy);
    m_dragFocus.notify = onDragFocus;
    wl_signal_add(&drag->events.focus, &m_dragFocus);
    m_dragDrop.notify = onDragDrop;
    wl_signal_add(&drag->events.drop, &m_dragDrop);
    updateDragModifierClient(pointerDrag(m_seat) != nullptr ? drag->focus_client : nullptr);
    notifyPointerModifiers();
    m_cursor.handleDataDragStarted();
    m_toplevelDrags->start(drag);
    if (drag->icon == nullptr) {
      return;
    }
    // Scene node is destroyed with the icon; no extra listener needed.
    wlr_scene_drag_icon_create(m_roots.tree(SceneRoot::DragIcon), drag->icon);
    wlr_scene_node_set_position(
        &m_roots.tree(SceneRoot::DragIcon)->node, static_cast<int>(m_cursor.wlr()->x),
        static_cast<int>(m_cursor.wlr()->y)
    );
  }

  void Seat::handleDragDestroy() {
    updateDragModifierClient(nullptr);
    wl_list_remove(&m_dragFocus.link);
    m_dragFocus.link = {};
    wl_list_remove(&m_dragDrop.link);
    m_dragDrop.link = {};
    wl_list_remove(&m_dragDestroy.link);
    m_dragDestroy.link.next = nullptr;
    m_dragDestroy.link.prev = nullptr;
    m_toplevelDrags->finish();
    m_cursor.handleDataDragEnded();
    m_focus.restoreActivatedViewKeyboardFocus();
  }

} // namespace umbriel
