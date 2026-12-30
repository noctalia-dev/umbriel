#include "server/tablet_devices.h"

#include "config/config.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "scene/desktop_output.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    const char* deviceName(const wlr_input_device* device) {
      return device->name != nullptr ? device->name : "unknown";
    }
  } // namespace

  TabletDevices::TabletDevices(Server& server) : m_server(server) {
    m_keyboardFocusChange.notify = onKeyboardFocusChange;
    wl_signal_add(&m_server.seat()->wlr()->keyboard_state.events.focus_change, &m_keyboardFocusChange);
  }

  TabletDevices::~TabletDevices() {
    wl_list_remove(&m_keyboardFocusChange.link);
    for (const auto& pad : m_pads) {
      wl_list_remove(&pad->destroy.link);
      wl_list_remove(&pad->button.link);
      wl_list_remove(&pad->ring.link);
      wl_list_remove(&pad->strip.link);
    }
    for (const auto& tablet : m_tablets) {
      wl_list_remove(&tablet->destroy.link);
    }
  }

  void TabletDevices::applyConfig() {
    for (const auto& tablet : m_tablets) {
      applyTabletConfig(*tablet);
    }
    for (const auto& pad : m_pads) {
      applyPadConfig(*pad);
    }
  }

  void TabletDevices::addTablet(wlr_input_device* device) {
    auto tablet = std::make_unique<Tablet>();
    tablet->owner = this;
    tablet->device = device;
    // Notify paired pads before wlroots removes the protocol tablet.
    tablet->destroy.notify = onTabletDestroy;
    wl_signal_add(&device->events.destroy, &tablet->destroy);
    tablet->v2 = wlr_tablet_create(m_server.tabletManager(), m_server.seat()->wlr(), device);
    m_server.cursor()->attachInputDevice(device);
    applyTabletConfig(*tablet);
    m_tablets.push_back(std::move(tablet));
    pairPads();
    kLog.info("input: added tablet '{}'", deviceName(device));
  }

  void TabletDevices::applyTabletConfig(Tablet& tablet) {
    if (wlr_input_device_is_libinput(tablet.device) == 0) {
      kLog.debug("input: tablet '{}' is not a libinput device; tablet settings skipped", deviceName(tablet.device));
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(tablet.device);
    if (libinputDevice == nullptr) {
      return;
    }
    const Config::Input::Tablet& cfg = config().input.tablet;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, cfg.enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!cfg.enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(tablet.device));
    }
    if (libinput_device_config_left_handed_is_available(libinputDevice) != 0
        && libinput_device_config_left_handed_set(libinputDevice, cfg.leftHanded) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
      kLog.warn("input: failed to apply input.tablet.left_handed to '{}'", deviceName(tablet.device));
    }
    if (libinput_device_config_calibration_has_matrix(libinputDevice) != 0) {
      if (cfg.calibrationMatrix.has_value()) {
        libinput_device_config_calibration_set_matrix(libinputDevice, cfg.calibrationMatrix->data());
      } else {
        // Removing the key on reload restores the device default.
        float matrix[6] = {};
        libinput_device_config_calibration_get_default_matrix(libinputDevice, matrix);
        libinput_device_config_calibration_set_matrix(libinputDevice, matrix);
      }
    }
    remap();
  }

  void TabletDevices::addPad(wlr_input_device* device) {
    auto pad = std::make_unique<Pad>();
    pad->owner = this;
    pad->device = device;
    wlr_tablet_pad* wlrPad = wlr_tablet_pad_from_input_device(device);
    // Leave the focused surface while the protocol pad is still alive.
    pad->destroy.notify = onPadDestroy;
    wl_signal_add(&device->events.destroy, &pad->destroy);
    pad->v2 = wlr_tablet_pad_create(m_server.tabletManager(), m_server.seat()->wlr(), device);
    pad->button.notify = onPadButton;
    wl_signal_add(&wlrPad->events.button, &pad->button);
    pad->ring.notify = onPadRing;
    wl_signal_add(&wlrPad->events.ring, &pad->ring);
    pad->strip.notify = onPadStrip;
    wl_signal_add(&wlrPad->events.strip, &pad->strip);
    applyPadConfig(*pad);
    m_pads.push_back(std::move(pad));
    pairPads();
    // Deliver an initial enter to the keyboard-focused surface so a client
    // already holding focus gets the pad without a focus change.
    if (wlr_surface* focused = m_server.seat()->wlr()->keyboard_state.focused_surface;
        focused != nullptr && m_pads.back()->tablet != nullptr) {
      Pad* entry = m_pads.back().get();
      entry->enteredSurface = focused;
      wlr_tablet_v2_tablet_pad_notify_enter(entry->v2, entry->tablet->v2, focused);
    }
    kLog.info("input: added tablet pad '{}'", deviceName(device));
  }

  void TabletDevices::applyPadConfig(Pad& pad) {
    if (wlr_input_device_is_libinput(pad.device) == 0) {
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(pad.device);
    if (libinputDevice == nullptr) {
      return;
    }
    const bool enabled = config().input.tablet.enabled;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(pad.device));
    }
  }

  void TabletDevices::pairPads() {
    for (const auto& pad : m_pads) {
      Tablet* match = nullptr;
      for (const auto& candidate : m_tablets) {
        if (wlr_input_device_is_libinput(pad->device) != 0 && wlr_input_device_is_libinput(candidate->device) != 0) {
          libinput_device* padHandle = wlr_libinput_get_device_handle(pad->device);
          libinput_device* tabletHandle = wlr_libinput_get_device_handle(candidate->device);
          if (padHandle != nullptr
              && tabletHandle != nullptr
              && libinput_device_get_device_group(padHandle) == libinput_device_get_device_group(tabletHandle)) {
            match = candidate.get();
            break;
          }
        }
      }
      if (match == nullptr && m_tablets.size() == 1) {
        match = m_tablets.front().get();
      }
      if (pad->tablet != match && pad->enteredSurface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->enteredSurface);
        pad->enteredSurface = nullptr;
      }
      pad->tablet = match;
    }
  }

  void TabletDevices::remap() {
    const Config::Input::Tablet& cfg = config().input.tablet;
    for (const auto& tablet : m_tablets) {
      wlr_box region{};
      wlr_output* output = nullptr;
      if (cfg.mapToFocusedWindow) {
        if (View* view = View::fromSurface(m_server.seat()->wlr()->keyboard_state.focused_surface)) {
          const wlr_box geo = view->geometryBox();
          if (geo.width > 0 && geo.height > 0) {
            region = {view->layoutTargetX(), view->layoutTargetY(), geo.width, geo.height};
          }
        }
      }
      if (wlr_box_empty(&region) && (cfg.mapToFocusedWindow || cfg.mapToFocusedOutput)) {
        if (DesktopOutput* out = m_server.outputs().focused()) {
          output = out->wlr();
        }
      }
      if (wlr_box_empty(&region) && output == nullptr && !cfg.mapToOutput.empty()) {
        if (DesktopOutput* out = m_server.desktopOutputs().named(cfg.mapToOutput)) {
          output = out->wlr();
        }
      }
      wlr_cursor_map_input_to_region(m_server.cursor()->wlr(), tablet->device, &region);
      wlr_cursor_map_input_to_output(m_server.cursor()->wlr(), tablet->device, output);
    }
  }

  wlr_tablet_v2_tablet* TabletDevices::v2From(const wlr_tablet* tablet) const {
    if (tablet == nullptr) {
      return nullptr;
    }
    for (const auto& entry : m_tablets) {
      if (&tablet->base == entry->device) {
        return entry->v2;
      }
    }
    return nullptr;
  }

  void TabletDevices::onTabletDestroy(wl_listener* listener, void* /*data*/) {
    Tablet* watch;
    watch = wl_container_of(listener, watch, destroy);
    TabletDevices* self = watch->owner;
    self->m_server.cursor()->forgetAbsoluteDevice(watch->device);
    wl_list_remove(&watch->destroy.link);
    for (const auto& pad : self->m_pads) {
      if (pad->tablet != watch) {
        continue;
      }
      if (pad->enteredSurface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->enteredSurface);
        pad->enteredSurface = nullptr;
      }
      pad->tablet = nullptr;
    }
    std::erase_if(self->m_tablets, [watch](const std::unique_ptr<Tablet>& entry) { return entry.get() == watch; });
    self->pairPads();
  }

  void TabletDevices::onPadButton(wl_listener* listener, void* data) {
    Pad* watch;
    watch = wl_container_of(listener, watch, button);
    auto* event = static_cast<wlr_tablet_pad_button_event*>(data);
    if (event->state == WLR_BUTTON_PRESSED) {
      watch->owner->m_server.notifyInputActivity();
    } else {
      watch->owner->m_server.notifyIdleActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_button(
        watch->v2, event->button, event->time_msec,
        event->state == WLR_BUTTON_PRESSED ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED
                                           : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED
    );
  }

  void TabletDevices::onPadRing(wl_listener* listener, void* data) {
    Pad* watch;
    watch = wl_container_of(listener, watch, ring);
    auto* event = static_cast<wlr_tablet_pad_ring_event*>(data);
    if (event->position < 0) {
      watch->owner->m_server.notifyIdleActivity();
    } else {
      watch->owner->m_server.notifyInputActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_ring(
        watch->v2, event->ring, event->position, event->source == WLR_TABLET_PAD_RING_SOURCE_FINGER, event->time_msec
    );
  }

  void TabletDevices::onPadStrip(wl_listener* listener, void* data) {
    Pad* watch;
    watch = wl_container_of(listener, watch, strip);
    auto* event = static_cast<wlr_tablet_pad_strip_event*>(data);
    if (event->position < 0) {
      watch->owner->m_server.notifyIdleActivity();
    } else {
      watch->owner->m_server.notifyInputActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_strip(
        watch->v2, event->strip, event->position, event->source == WLR_TABLET_PAD_STRIP_SOURCE_FINGER, event->time_msec
    );
  }

  void TabletDevices::onKeyboardFocusChange(wl_listener* listener, void* data) {
    TabletDevices* self;
    self = wl_container_of(listener, self, m_keyboardFocusChange);
    auto* event = static_cast<wlr_seat_keyboard_focus_change_event*>(data);
    for (const auto& pad : self->m_pads) {
      if (pad->tablet == nullptr) {
        continue;
      }
      if (pad->enteredSurface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->enteredSurface);
        pad->enteredSurface = nullptr;
      }
      if (event->new_surface != nullptr) {
        pad->enteredSurface = event->new_surface;
        wlr_tablet_v2_tablet_pad_notify_enter(pad->v2, pad->tablet->v2, event->new_surface);
      }
    }
  }

  void TabletDevices::onPadDestroy(wl_listener* listener, void* /*data*/) {
    Pad* watch;
    watch = wl_container_of(listener, watch, destroy);
    TabletDevices* self = watch->owner;
    wl_list_remove(&watch->destroy.link);
    wl_list_remove(&watch->button.link);
    wl_list_remove(&watch->ring.link);
    wl_list_remove(&watch->strip.link);
    if (watch->enteredSurface != nullptr) {
      wlr_tablet_v2_tablet_pad_notify_leave(watch->v2, watch->enteredSurface);
    }
    std::erase_if(self->m_pads, [watch](const std::unique_ptr<Pad>& entry) { return entry.get() == watch; });
    self->pairPads();
  }

} // namespace umbriel
