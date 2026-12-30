#include "server/touch_devices.h"

#include "config/config.h"
#include "core/log.h"
#include "input/cursor.h"
#include "scene/desktop_output.h"
#include "server/server.h"
#include "wlr.h"

#include <span>
#include <string_view>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    const char* deviceName(const wlr_input_device* device) {
      return device->name != nullptr ? device->name : "unknown";
    }

    // A touchscreen is a physical panel, so with no map_to_output it follows the output the device reports, or else
    // the only enabled built-in panel. Two built-in panels are ambiguous and leave the device on the full layout.
    DesktopOutput* defaultTouchOutput(std::span<DesktopOutput* const> outputs, const char* reported) {
      DesktopOutput* builtin = nullptr;
      bool ambiguous = false;
      for (DesktopOutput* output : outputs) {
        if (!output->wlr()->enabled) {
          continue;
        }
        const std::string_view name = output->wlr()->name;
        if (reported != nullptr && name == reported) {
          return output;
        }
        if (name.starts_with("eDP-") || name.starts_with("LVDS-") || name.starts_with("DSI-")) {
          ambiguous = builtin != nullptr;
          builtin = output;
        }
      }
      return ambiguous ? nullptr : builtin;
    }
  } // namespace

  TouchDevices::~TouchDevices() {
    for (const auto& touch : m_devices) {
      wl_list_remove(&touch->destroy.link);
    }
  }

  void TouchDevices::add(wlr_input_device* device) {
    auto touch = std::make_unique<Device>();
    touch->owner = this;
    touch->device = device;
    touch->destroy.notify = onDestroy;
    wl_signal_add(&device->events.destroy, &touch->destroy);
    m_server.cursor()->attachInputDevice(device);
    applyConfig(device);
    m_devices.push_back(std::move(touch));
    kLog.info("input: added touch device '{}'", deviceName(device));
  }

  void TouchDevices::onDestroy(wl_listener* listener, void* /*data*/) {
    Device* watch;
    watch = wl_container_of(listener, watch, destroy);
    TouchDevices* self = watch->owner;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(self->m_devices, [watch](const std::unique_ptr<Device>& entry) { return entry.get() == watch; });
    self->m_server.updateSeatCapabilities();
  }

  void TouchDevices::applyConfig() {
    for (const auto& touch : m_devices) {
      applyConfig(touch->device);
    }
  }

  void TouchDevices::applyConfig(wlr_input_device* device) {
    if (wlr_input_device_is_libinput(device) == 0) {
      kLog.debug("input: touch device '{}' is not a libinput device; touch settings skipped", deviceName(device));
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(device);
    if (libinputDevice == nullptr) {
      return;
    }
    const Config::Input::Touch& cfg = config().input.touch;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, cfg.enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!cfg.enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(device));
    }
  }

  void TouchDevices::remap() {
    const Config::Input::Touch& cfg = config().input.touch;
    for (const auto& touch : m_devices) {
      // wlroots leaves output_name unset for libinput devices; fall back to libinput's WL_OUTPUT udev property.
      const char* reported = wlr_touch_from_input_device(touch->device)->output_name;
      if (reported == nullptr && wlr_input_device_is_libinput(touch->device)) {
        reported = libinput_device_get_output_name(wlr_libinput_get_device_handle(touch->device));
      }
      DesktopOutput* target = !cfg.mapToOutput.empty() ? m_server.desktopOutputs().named(cfg.mapToOutput)
                                                       : defaultTouchOutput(m_server.desktopOutputs().all(), reported);
      wlr_cursor_map_input_to_output(
          m_server.cursor()->wlr(), touch->device, target != nullptr ? target->wlr() : nullptr
      );
    }
  }

} // namespace umbriel
