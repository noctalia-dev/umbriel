#include "input/tablet_tools.h"

#include "config/config.h"
#include "core/event_time.h"
#include "core/listener.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/hit_rules.h"
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <linux/input-event-codes.h>

namespace umbriel {

  TabletTools::Tool::~Tool() {
    removeListener(destroy);
    removeListener(setCursor);
  }

  TabletTools::TabletTools(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path)
      : m_cursor(cursor), m_session(session), m_targets(targets), m_path(path),
        m_manager(wlr_tablet_v2_create(session.seat.seat()->display)) {
    auto& events = cursor.wlr()->events;
    m_axis.notify = onAxis;
    wl_signal_add(&events.tablet_tool_axis, &m_axis);
    m_proximity.notify = onProximity;
    wl_signal_add(&events.tablet_tool_proximity, &m_proximity);
    m_tip.notify = onTip;
    wl_signal_add(&events.tablet_tool_tip, &m_tip);
    m_button.notify = onButton;
    wl_signal_add(&events.tablet_tool_button, &m_button);
  }

  TabletTools::~TabletTools() {
    for (wl_listener* listener : {&m_axis, &m_proximity, &m_tip, &m_button}) {
      wl_list_remove(&listener->link);
    }
  }

  bool TabletTools::near() const {
    return std::ranges::any_of(m_tools, [](const auto& tool) { return tool->inProximity; });
  }

  bool TabletTools::tipDown() const {
    return std::ranges::any_of(m_tools, [](const auto& tool) { return tool->tipDown; });
  }

  void TabletTools::onAxis(wl_listener* listener, void* data) {
    TabletTools* self;
    self = wl_container_of(listener, self, m_axis);
    self->handleAxis(*static_cast<wlr_tablet_tool_axis_event*>(data));
  }

  void TabletTools::onProximity(wl_listener* listener, void* data) {
    TabletTools* self;
    self = wl_container_of(listener, self, m_proximity);
    self->handleProximity(*static_cast<wlr_tablet_tool_proximity_event*>(data));
  }

  void TabletTools::onTip(wl_listener* listener, void* data) {
    TabletTools* self;
    self = wl_container_of(listener, self, m_tip);
    self->handleTip(*static_cast<wlr_tablet_tool_tip_event*>(data));
  }

  void TabletTools::onButton(wl_listener* listener, void* data) {
    TabletTools* self;
    self = wl_container_of(listener, self, m_button);
    self->handleButton(*static_cast<wlr_tablet_tool_button_event*>(data));
  }

  void TabletTools::onToolDestroy(wl_listener* listener, void* /*data*/) {
    Tool* tool;
    tool = wl_container_of(listener, tool, destroy);
    TabletTools* self = tool->owner;
    self->m_path.bindings.pendingReleases().forgetSource(tool->tool);
    if (tool->emulating && tool->tipDown) {
      self->pressEmulated(*tool, monotonicMsec(), BTN_LEFT, false);
    }
    self->m_cursor.buttons().forgetSource(tool->tool);
    // Removal ends proximity even if an implicit grab would defer a normal proximity-out.
    wlr_tablet_tool_v2_end_grab(tool->v2);
    wlr_send_tablet_v2_tablet_tool_proximity_out(tool->v2);
    if (tool->inProximity) {
      self->m_targets.focus.notePointerHover(nullptr);
    }
    std::erase_if(self->m_tools, [tool](const std::unique_ptr<Tool>& entry) { return entry.get() == tool; });
  }

  void TabletTools::onToolSetCursor(wl_listener* listener, void* data) {
    Tool* tool;
    tool = wl_container_of(listener, tool, setCursor);
    const auto* event = static_cast<wlr_tablet_v2_event_cursor*>(data);
    CursorImage& image = tool->owner->m_cursor.image();
    if (image.overridden()
        || tool->v2->focused_surface == nullptr
        || event->seat_client == nullptr
        || wl_resource_get_client(tool->v2->focused_surface->resource) != event->seat_client->client) {
      return;
    }
    image.client().setSurface(event->surface, event->hotspot_x, event->hotspot_y, event->seat_client->client);
  }

  TabletTools::Tool* TabletTools::known(const wlr_tablet_tool* tool) const {
    const auto entry = std::ranges::find_if(m_tools, [tool](const auto& candidate) { return candidate->tool == tool; });
    return entry != m_tools.end() ? entry->get() : nullptr;
  }

  TabletTools::Tool& TabletTools::adopt(wlr_tablet_tool* wlrTool) {
    if (Tool* existing = known(wlrTool)) {
      return *existing;
    }
    auto tool = std::make_unique<Tool>();
    tool->owner = this;
    tool->tool = wlrTool;
    // Finish the interaction before wlroots sends removed and destroys the protocol tool.
    tool->destroy.notify = onToolDestroy;
    wl_signal_add(&wlrTool->events.destroy, &tool->destroy);
    tool->v2 = wlr_tablet_tool_create(m_manager, m_session.seat.seat(), wlrTool);
    tool->setCursor.notify = onToolSetCursor;
    wl_signal_add(&tool->v2->events.set_cursor, &tool->setCursor);
    m_tools.push_back(std::move(tool));
    return *m_tools.back();
  }

  void TabletTools::setEmulating(Tool& tool, bool emulating) {
    if (tool.emulating == emulating) {
      return;
    }
    if (emulating) {
      // Native → emulating: end the client's stroke cleanly.
      if (tool.v2->focused_surface != nullptr) {
        wlr_tablet_v2_tablet_tool_notify_proximity_out(tool.v2);
      }
    } else {
      // Emulating → native: the surface must never receive doubled pointer and
      // tablet input for the same stroke.
      m_cursor.focus().clearOverridingGrab();
    }
    tool.emulating = emulating;
  }

  void TabletTools::pressEmulated(const Tool& tool, uint32_t timeMsec, uint32_t button, bool pressed) {
    m_cursor.buttons().handle(
        tool.tool, timeMsec, button, pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED
    );
    wlr_seat_pointer_notify_frame(m_session.seat.seat());
  }

  void TabletTools::mapTablet(wlr_tablet* tablet) const {
    const InputConfig::Tablet& configured = config().input.tablet;
    wlr_box region{};
    const DesktopOutput* output = nullptr;
    if (configured.mapToFocusedWindow) {
      if (const View* view = m_targets.focus.seatWindow()) {
        const wlr_box geo = view->role().geometry();
        if (geo.width > 0 && geo.height > 0) {
          region = {view->motion().targetX(), view->motion().targetY(), geo.width, geo.height};
        }
      }
    }
    if (wlr_box_empty(&region)) {
      if (configured.mapToFocusedWindow || configured.mapToFocusedOutput) {
        output = m_targets.focus.output();
      }
      if (output == nullptr && !configured.mapToOutput.empty()) {
        output = m_targets.outputs.named(configured.mapToOutput);
      }
    }
    wlr_cursor_map_input_to_region(m_cursor.wlr(), &tablet->base, &region);
    wlr_cursor_map_input_to_output(m_cursor.wlr(), &tablet->base, output != nullptr ? output->wlr() : nullptr);
  }

  void TabletTools::move(uint32_t timeMsec, Tool& tool, wlr_tablet* tablet, const wlr_tablet_tool_axis_event* axis) {
    PointerConstraints& constraints = m_cursor.constraints();
    wlr_cursor* cursor = m_cursor.wlr();
    const bool locked = constraints.refreshLock();
    const Cursor::Motion motion{.oldX = cursor->x, .oldY = cursor->y};
    mapTablet(tablet);
    const bool relative = tool.tool->type == WLR_TABLET_TOOL_TYPE_MOUSE || tool.tool->type == WLR_TABLET_TOOL_TYPE_LENS;
    double lx = 0;
    double ly = 0;
    if (locked) {
      // Map the tool without moving the locked pointer, including on proximity-in.
      wlr_cursor_absolute_to_layout_coords(cursor, &tablet->base, tool.x, tool.y, &lx, &ly);
    } else {
      if (relative && axis != nullptr) {
        wlr_cursor_move(cursor, &tablet->base, axis->dx, axis->dy);
      } else {
        wlr_cursor_warp_absolute(cursor, &tablet->base, tool.x, tool.y);
      }
      lx = cursor->x;
      ly = cursor->y;
    }

    auto* v2tablet = static_cast<wlr_tablet_v2_tablet*>(tablet->data);
    wlr_seat* seat = m_session.seat.seat();
    // Emulation wholesale: no tablet-v2 handle for this device, or a compositor state (overview, grab, lock, drag) that
    // must see a plain pointer. A stroke already being emulated stays emulated for its whole tip-down so a mid-stroke
    // bind of tablet-v2 cannot split it.
    const bool emulate = v2tablet == nullptr
        || m_targets.desktop.overview.active()
        || !m_targets.hold.none()
        || m_session.state.hidden()
        || seat->drag != nullptr
        || (tool.emulating && tool.tipDown);

    // A native stroke stays with its grab even if a pointer lock starts mid-stroke.
    if (!emulate
        && tool.v2->focused_surface != nullptr
        && (tool.tipDown || wlr_tablet_tool_v2_has_implicit_grab(tool.v2))) {
      const SurfacePoint local = m_cursor.surfacePointAt(tool.v2->focused_surface, lx, ly).value_or(SurfacePoint{});
      wlr_tablet_v2_tablet_tool_notify_motion(tool.v2, local.sx, local.sy);
      m_cursor.forwardEffectPointer();
      return;
    }

    if (locked) {
      setEmulating(tool, true);
      if (relative) {
        if (axis != nullptr && (axis->dx != 0 || axis->dy != 0)) {
          constraints.noteRelativeMotion();
          m_path.seat.sendRelativeMotion(timeMsec, axis->dx, axis->dy, axis->dx, axis->dy);
        }
      } else if (axis == nullptr || (axis->updated_axes & (WLR_TABLET_TOOL_AXIS_X | WLR_TABLET_TOOL_AXIS_Y)) != 0) {
        constraints.lockedAbsoluteMotion(&tablet->base, timeMsec, lx, ly);
      }
      return;
    }
    const auto emulateMotion = [&] {
      setEmulating(tool, true);
      m_cursor.processMotion(timeMsec, motion);
      wlr_seat_pointer_notify_frame(seat);
    };
    if (emulate) {
      emulateMotion();
      return;
    }

    SurfaceHit pointed = m_targets.hitTest.viewAt(lx, ly);
    if (pointed.surface == nullptr || !wlr_surface_accepts_tablet_v2(pointed.surface, v2tablet)) {
      emulateMotion();
      return;
    }

    // Native hover.
    m_targets.focus.notePointerHover(pointed.view);
    setEmulating(tool, false);
    m_cursor.hover().crossOutput();
    if (config().input.focus.followsMouseEnabled()
        && pointed.layer == nullptr
        && pointed.view != nullptr
        && pointed.view->mapped()) {
      pointed = m_cursor.hover().follow(pointed, {.oldX = motion.oldX, .oldY = motion.oldY});
      if (pointed.surface == nullptr) {
        emulateMotion();
        return;
      }
    }
    wlr_tablet_v2_tablet_tool_notify_proximity_in(tool.v2, v2tablet, pointed.surface);
    wlr_tablet_v2_tablet_tool_notify_motion(tool.v2, pointed.sx, pointed.sy);
    m_cursor.forwardEffectPointer();
  }

  void TabletTools::noteUse(bool started) {
    m_path.capture.suspend();
    m_cursor.noteActivity();
    if (started) {
      m_path.activity.noteStarted();
    } else {
      m_path.activity.noteContinued();
    }
  }

  void TabletTools::handleAxis(const wlr_tablet_tool_axis_event& event) {
    noteUse(true);
    Tool& tool = adopt(event.tool);
    if ((event.updated_axes & WLR_TABLET_TOOL_AXIS_X) != 0) {
      tool.x = event.x;
    }
    if ((event.updated_axes & WLR_TABLET_TOOL_AXIS_Y) != 0) {
      tool.y = event.y;
    }
    move(event.time_msec, tool, event.tablet, &event);
    if (tool.emulating) {
      return;
    }
    if ((event.updated_axes & WLR_TABLET_TOOL_AXIS_PRESSURE) != 0) {
      wlr_tablet_v2_tablet_tool_notify_pressure(tool.v2, event.pressure);
    }
    if ((event.updated_axes & WLR_TABLET_TOOL_AXIS_TILT_X) != 0) {
      tool.tiltX = event.tilt_x;
    }
    if ((event.updated_axes & WLR_TABLET_TOOL_AXIS_TILT_Y) != 0) {
      tool.tiltY = event.tilt_y;
    }
    if ((event.updated_axes & (WLR_TABLET_TOOL_AXIS_TILT_X | WLR_TABLET_TOOL_AXIS_TILT_Y)) != 0) {
      wlr_tablet_v2_tablet_tool_notify_tilt(tool.v2, tool.tiltX, tool.tiltY);
    }
    if ((event.updated_axes & WLR_TABLET_TOOL_AXIS_DISTANCE) != 0) {
      wlr_tablet_v2_tablet_tool_notify_distance(tool.v2, event.distance);
    }
  }

  void TabletTools::handleProximity(const wlr_tablet_tool_proximity_event& event) {
    const bool entering = event.state == WLR_TABLET_TOOL_PROXIMITY_IN;
    noteUse(entering);
    if (entering) {
      Tool& tool = adopt(event.tool);
      tool.inProximity = true;
      tool.x = event.x;
      tool.y = event.y;
      move(event.time_msec, tool, event.tablet, nullptr);
      return;
    }
    // An unknown tool never produced events.
    Tool* tool = known(event.tool);
    if (tool == nullptr) {
      return;
    }
    // Release a tip that was left down through emulation.
    if (tool->emulating && tool->tipDown) {
      pressEmulated(*tool, event.time_msec, BTN_LEFT, false);
    }
    if (!tool->emulating && tool->v2->focused_surface != nullptr) {
      wlr_tablet_v2_tablet_tool_notify_proximity_out(tool->v2);
    }
    tool->tipDown = false;
    tool->inProximity = false;
    m_targets.focus.notePointerHover(nullptr);
  }

  void TabletTools::handleTip(const wlr_tablet_tool_tip_event& event) {
    const bool down = event.state == WLR_TABLET_TOOL_TIP_DOWN;
    noteUse(down);
    if (down) {
      m_path.bindings.cancelModifierTap();
    }
    Tool& tool = adopt(event.tool);
    tool.tipDown = down;
    if (tool.emulating) {
      pressEmulated(tool, event.time_msec, BTN_LEFT, down);
      return;
    }
    if (!down) {
      wlr_tablet_v2_tablet_tool_notify_up(tool.v2);
      return;
    }
    // Click-to-focus parity with a button press.
    const SurfaceHit hit = m_targets.hitTest.viewAt(m_cursor.wlr()->x, m_cursor.wlr()->y);
    if (!isXdgPopupSurface(hit.surface)) {
      if (hit.layer != nullptr) {
        hit.layer->focus();
      } else if (m_targets.desktop.layers.exclusiveKeyboard() == nullptr && hit.view != nullptr) {
        m_targets.focus.focusView(hit.view, FocusReason::PointerPress);
      }
    }
    wlr_tablet_v2_tablet_tool_notify_down(tool.v2);
    wlr_tablet_tool_v2_start_implicit_grab(tool.v2);
  }

  void TabletTools::handleButton(const wlr_tablet_tool_button_event& event) {
    const bool pressed = event.state == WLR_BUTTON_PRESSED;
    noteUse(pressed);
    const Tool& tool = adopt(event.tool);
    if (!tool.emulating) {
      wlr_tablet_v2_tablet_tool_notify_button(
          tool.v2, event.button,
          pressed ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED
      );
      return;
    }
    uint32_t mapped = event.button;
    if (mapped == BTN_STYLUS) {
      mapped = BTN_RIGHT;
    } else if (mapped == BTN_STYLUS2) {
      mapped = BTN_MIDDLE;
    } else if (mapped == BTN_STYLUS3) {
      mapped = BTN_SIDE;
    }
    pressEmulated(tool, event.time_msec, mapped, pressed);
  }

} // namespace umbriel
