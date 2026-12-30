#include "input/touch_devices.h"

#include "config/config.h"
#include "core/log.h"
#include "wlr.h"

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    const char* deviceName(const wlr_input_device* device) {
      return device->name != nullptr ? device->name : "unknown";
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
    wlr_cursor_attach_input_device(m_cursor, device);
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
    self->m_changed();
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
    const InputConfig::Touch& cfg = config().input.touch;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, cfg.enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!cfg.enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(device));
    }
  }

} // namespace umbriel
