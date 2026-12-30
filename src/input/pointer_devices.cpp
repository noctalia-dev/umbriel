#include "input/pointer_devices.h"

#include "config/chord.h"
#include "config/config.h"
#include "core/log.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "wlr.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    const char* deviceName(const wlr_input_device* device) {
      return device->name != nullptr ? device->name : "unknown";
    }

    void applyNaturalScroll(
        libinput_device* libinputDevice, const wlr_input_device* device, const std::optional<bool>& configured,
        std::string_view setting
    ) {
      if (libinput_device_config_scroll_has_natural_scroll(libinputDevice) == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      const bool enabled =
          configured.value_or(libinput_device_config_scroll_get_default_natural_scroll_enabled(libinputDevice) != 0);
      if (libinput_device_config_scroll_set_natural_scroll_enabled(libinputDevice, enabled)
          != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
      }
    }

    void applyLeftHanded(
        libinput_device* libinputDevice, const wlr_input_device* device, const std::optional<bool>& configured,
        std::string_view setting
    ) {
      if (libinput_device_config_left_handed_is_available(libinputDevice) == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      const bool enabled = configured.value_or(libinput_device_config_left_handed_get_default(libinputDevice) != 0);
      if (libinput_device_config_left_handed_set(libinputDevice, enabled) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configured) {
          kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default left-handed state for '{}'", deviceName(device));
        }
      }
    }

    void applyScrollMethod(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<ScrollMethod> configured,
        std::string_view setting
    ) {
      const uint32_t methods = libinput_device_config_scroll_get_methods(libinputDevice);
      if (methods == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      // applyScrollButton() runs first and owns on-button-down scrolling; restoring the default here would undo it.
      if (!configured
          && libinput_device_config_scroll_get_method(libinputDevice) == LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN) {
        return;
      }
      enum libinput_config_scroll_method method = libinput_device_config_scroll_get_default_method(libinputDevice);
      if (configured) {
        enum libinput_config_scroll_method requested = LIBINPUT_CONFIG_SCROLL_2FG;
        const char* requestedName = "two_finger";
        switch (*configured) {
        case ScrollMethod::TwoFinger:
          break;
        case ScrollMethod::Edge:
          requested = LIBINPUT_CONFIG_SCROLL_EDGE;
          requestedName = "edge";
          break;
        case ScrollMethod::None:
          requested = LIBINPUT_CONFIG_SCROLL_NO_SCROLL;
          requestedName = "none";
          break;
        }
        if (requested != LIBINPUT_CONFIG_SCROLL_NO_SCROLL && (methods & requested) == 0) {
          kLog.warn("input: '{}' does not support the {} scroll method", deviceName(device), requestedName);
          return;
        }
        method = requested;
      }
      if (libinput_device_config_scroll_set_method(libinputDevice, method) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configured) {
          kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default scroll method for '{}'", deviceName(device));
        }
      }
    }

    void applyClickMethod(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<ClickMethod> configured,
        std::string_view setting
    ) {
      const uint32_t methods = libinput_device_config_click_get_methods(libinputDevice);
      if (methods == 0) {
        if (configured) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), setting);
        }
        return;
      }
      enum libinput_config_click_method method = libinput_device_config_click_get_default_method(libinputDevice);
      if (configured) {
        enum libinput_config_click_method requested = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;
        const char* requestedName = "button_areas";
        switch (*configured) {
        case ClickMethod::ButtonAreas:
          break;
        case ClickMethod::ClickFinger:
          requested = LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER;
          requestedName = "clickfinger";
          break;
        }
        if ((methods & requested) == 0) {
          kLog.warn("input: '{}' does not support the {} click method", deviceName(device), requestedName);
          return;
        }
        method = requested;
      }
      if (libinput_device_config_click_set_method(libinputDevice, method) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configured) {
          kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default click method for '{}'", deviceName(device));
        }
      }
    }

    void applyTapButtonMap(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<TapButtonMap> configured,
        std::string_view setting
    ) {
      if (!configured) {
        if (libinput_device_config_tap_set_button_map(
                libinputDevice, libinput_device_config_tap_get_default_button_map(libinputDevice)
            )
            != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to restore the default tap button map for '{}'", deviceName(device));
        }
        return;
      }
      enum libinput_config_tap_button_map requested = LIBINPUT_CONFIG_TAP_MAP_LRM;
      switch (*configured) {
      case TapButtonMap::LeftRightMiddle:
        break;
      case TapButtonMap::LeftMiddleRight:
        requested = LIBINPUT_CONFIG_TAP_MAP_LMR;
        break;
      }
      if (libinput_device_config_tap_set_button_map(libinputDevice, requested) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", setting, deviceName(device));
      }
    }

    // libinput's on-button-down scrolling: while the configured button is held (or latched, with the lock), motion
    // turns into scroll events and the button itself stops clicking.
    void applyScrollButton(
        libinput_device* libinputDevice, const wlr_input_device* device, std::optional<uint32_t> configuredButton,
        std::optional<bool> configuredLock, std::string_view buttonSetting, std::string_view lockSetting
    ) {
      const bool supported =
          (libinput_device_config_scroll_get_methods(libinputDevice) & LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN) != 0;
      if (!supported) {
        if (configuredButton) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), buttonSetting);
        } else if (configuredLock) {
          kLog.warn("input: '{}' does not support {}", deviceName(device), lockSetting);
        }
        return;
      }

      if (!configuredButton) {
        if (configuredLock) {
          kLog.warn("input: '{}' ignores {} because {} is not set", deviceName(device), lockSetting, buttonSetting);
        }
        // The device may still carry a button-down method from an earlier config, so every default has to go back.
        if (libinput_device_config_scroll_set_method(
                libinputDevice, libinput_device_config_scroll_get_default_method(libinputDevice)
            ) != LIBINPUT_CONFIG_STATUS_SUCCESS
            || libinput_device_config_scroll_set_button(
                   libinputDevice, libinput_device_config_scroll_get_default_button(libinputDevice)
               ) != LIBINPUT_CONFIG_STATUS_SUCCESS
            || libinput_device_config_scroll_set_button_lock(
                   libinputDevice, libinput_device_config_scroll_get_default_button_lock(libinputDevice)
               ) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to restore the default scroll button state for '{}'", deviceName(device));
        }
        return;
      }

      if (libinput_device_config_scroll_set_button(libinputDevice, *configuredButton)
          != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        const char* name = mouseButtonName(*configuredButton);
        kLog.warn(
            "input: could not apply {} to '{}': the device has no {} button", buttonSetting, deviceName(device),
            name != nullptr ? name : "such"
        );
        return;
      }
      if (libinput_device_config_scroll_set_method(libinputDevice, LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN)
          != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", buttonSetting, deviceName(device));
        return;
      }
      const auto lockState = configuredLock.value_or(
                                 libinput_device_config_scroll_get_default_button_lock(libinputDevice)
                                 == LIBINPUT_CONFIG_SCROLL_BUTTON_LOCK_ENABLED
                             )
          ? LIBINPUT_CONFIG_SCROLL_BUTTON_LOCK_ENABLED
          : LIBINPUT_CONFIG_SCROLL_BUTTON_LOCK_DISABLED;
      if (libinput_device_config_scroll_set_button_lock(libinputDevice, lockState) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn("input: failed to apply {} to '{}'", lockSetting, deviceName(device));
      }
    }

    void applyMouseAcceleration(
        libinput_device* libinputDevice, const wlr_input_device* device,
        const std::optional<AccelProfile>& configuredProfile, const std::optional<double>& configuredSensitivity,
        std::string_view accelSetting, std::string_view sensitivitySetting
    ) {
      if (libinput_device_config_accel_is_available(libinputDevice) == 0) {
        return;
      }

      if (!configuredProfile) {
        const auto profile = libinput_device_config_accel_get_default_profile(libinputDevice);
        if (libinput_device_config_accel_set_profile(libinputDevice, profile) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to restore the default acceleration profile for '{}'", deviceName(device));
          return;
        }
      } else {
        enum libinput_config_accel_profile profile = LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT;
        const char* profileName = "flat";
        switch (configuredProfile->kind) {
        case AccelProfile::Kind::Flat:
          break;
        case AccelProfile::Kind::Adaptive:
          profile = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
          profileName = "adaptive";
          break;
        case AccelProfile::Kind::Custom:
          profile = LIBINPUT_CONFIG_ACCEL_PROFILE_CUSTOM;
          profileName = "custom";
          break;
        }
        if ((libinput_device_config_accel_get_profiles(libinputDevice) & profile) == 0) {
          kLog.warn("input: '{}' does not support the {} acceleration profile", deviceName(device), profileName);
          return;
        }

        if (configuredProfile->kind == AccelProfile::Kind::Custom) {
          libinput_config_accel* acceleration = libinput_config_accel_create(profile);
          if (acceleration == nullptr) {
            kLog.warn("input: failed to create custom acceleration profile for '{}'", deviceName(device));
            return;
          }
          const auto pointsStatus = libinput_config_accel_set_points(
              acceleration, LIBINPUT_ACCEL_TYPE_MOTION, configuredProfile->step, configuredProfile->points.size(),
              configuredProfile->points.data()
          );
          const auto applyStatus = pointsStatus == LIBINPUT_CONFIG_STATUS_SUCCESS
              ? libinput_device_config_accel_apply(libinputDevice, acceleration)
              : pointsStatus;
          libinput_config_accel_destroy(acceleration);
          if (applyStatus != LIBINPUT_CONFIG_STATUS_SUCCESS) {
            kLog.warn("input: failed to apply {} to '{}'", accelSetting, deviceName(device));
          }
          return;
        }

        if (libinput_device_config_accel_set_profile(libinputDevice, profile) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to apply {} to '{}'", accelSetting, deviceName(device));
          return;
        }
      }

      const double sensitivity =
          configuredSensitivity.value_or(libinput_device_config_accel_get_default_speed(libinputDevice));
      if (libinput_device_config_accel_set_speed(libinputDevice, sensitivity) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        if (configuredSensitivity) {
          kLog.warn("input: failed to apply {} to '{}'", sensitivitySetting, deviceName(device));
        } else {
          kLog.warn("input: failed to restore the default acceleration speed for '{}'", deviceName(device));
        }
      }
    }

  } // namespace

  PointerDevices::PointerDevices(wl_display* display, Cursor& cursor, Bindings& bindings, InputCapture& capture)
      : m_cursor(cursor), m_bindings(bindings), m_capture(capture) {
    m_newVirtual.notify = onNewVirtual;
    wl_signal_add(&wlr_virtual_pointer_manager_v1_create(display)->events.new_virtual_pointer, &m_newVirtual);
  }

  PointerDevices::~PointerDevices() {
    wl_list_remove(&m_newVirtual.link);
    for (const auto& pointer : m_devices) {
      wl_list_remove(&pointer->destroy.link);
    }
    for (const auto& pointer : m_virtual) {
      wl_list_remove(&pointer->destroy.link);
    }
  }

  void PointerDevices::onNewVirtual(wl_listener* listener, void* data) {
    PointerDevices* self;
    self = wl_container_of(listener, self, m_newVirtual);
    self->addVirtual(*static_cast<wlr_virtual_pointer_v1_new_pointer_event*>(data));
  }

  void PointerDevices::addVirtual(const wlr_virtual_pointer_v1_new_pointer_event& event) {
    wlr_virtual_pointer_v1* vpointer = event.new_pointer;
    auto device = std::make_unique<Virtual>();
    device->owner = this;
    device->vpointer = vpointer;
    device->destroy.notify = onVirtualDestroy;
    wl_resource_add_destroy_listener(vpointer->resource, &device->destroy);

    // Attach to the cursor exactly like a physical pointer (see add), so a virtual pointer runs the same Cursor
    // pipeline: hover, click-to-focus, mouse binds, and interactive move and resize.
    m_cursor.attachInputDevice(&vpointer->pointer.base);
    if (event.suggested_output != nullptr) {
      wlr_cursor_map_input_to_output(m_cursor.wlr(), &vpointer->pointer.base, event.suggested_output);
    }
    m_virtual.push_back(std::move(device));
  }

  void PointerDevices::onVirtualDestroy(wl_listener* listener, void* /*data*/) {
    Virtual* device;
    device = wl_container_of(listener, device, destroy);
    PointerDevices* self = device->owner;
    // wlr_cursor detaches the device itself when the pointer is destroyed.
    self->m_bindings.pendingReleases().forgetSource(&device->vpointer->pointer.base);
    self->m_cursor.forgetAbsoluteDevice(&device->vpointer->pointer.base);
    wl_list_remove(&device->destroy.link);
    std::erase_if(self->m_virtual, [device](const std::unique_ptr<Virtual>& pointer) {
      return pointer.get() == device;
    });
  }

  void PointerDevices::add(wlr_input_device* device) {
    m_capture.addPointer(device);
    attach(device);
  }

  void PointerDevices::addEmulated(wlr_input_device* device) { attach(device); }

  void PointerDevices::attach(wlr_input_device* device) {
    auto pointer = std::make_unique<Device>();
    pointer->owner = this;
    pointer->device = device;
    pointer->destroy.notify = onDestroy;
    wl_signal_add(&device->events.destroy, &pointer->destroy);
    applyConfig(device);
    m_cursor.attachInputDevice(device);
    m_devices.push_back(std::move(pointer));
  }

  void PointerDevices::applyConfig() {
    for (const auto& pointer : m_devices) {
      applyConfig(pointer->device);
    }
  }

  void PointerDevices::onDestroy(wl_listener* listener, void* /*data*/) {
    Device* watch;
    watch = wl_container_of(listener, watch, destroy);
    PointerDevices* self = watch->owner;
    self->m_bindings.pendingReleases().forgetSource(watch->device);
    self->m_cursor.forgetAbsoluteDevice(watch->device);
    self->m_capture.removePointer(watch->device);
    wl_list_remove(&watch->destroy.link);
    std::erase_if(self->m_devices, [watch](const std::unique_ptr<Device>& pointer) { return pointer.get() == watch; });
  }

  void PointerDevices::applyConfig(wlr_input_device* device) {
    if (!wlr_input_device_is_libinput(device)) {
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(device);
    if (libinputDevice == nullptr) {
      return;
    }

    const InputConfig& input = config().input;
    const InputConfig::Device* override = input.findDevice(device->name != nullptr ? device->name : "");

    const bool isTouchpad = libinput_device_config_tap_get_finger_count(libinputDevice) > 0;
    const bool enabled =
        override != nullptr && override->enabled ? *override->enabled : !isTouchpad || input.touchpad.enabled;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(device));
    }
    if (!enabled) {
      return;
    }

    if (isTouchpad) {
      const std::optional<bool>& tap = override != nullptr && override->tap ? override->tap : input.touchpad.tap;
      const auto tapState =
          tap.value_or(libinput_device_config_tap_get_default_enabled(libinputDevice) == LIBINPUT_CONFIG_TAP_ENABLED)
          ? LIBINPUT_CONFIG_TAP_ENABLED
          : LIBINPUT_CONFIG_TAP_DISABLED;
      if (libinput_device_config_tap_set_enabled(libinputDevice, tapState) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn(
            "input: failed to apply {} to '{}'",
            override != nullptr && override->tap ? "input.device.tap" : "input.touchpad.tap", deviceName(device)
        );
      }
      const bool hasTapDragOverride = override != nullptr && override->tapAndDrag.has_value();
      const std::optional<bool>& tapAndDrag = hasTapDragOverride ? override->tapAndDrag : input.touchpad.tapAndDrag;
      const auto tapDragState =
          tapAndDrag.value_or(
              libinput_device_config_tap_get_default_drag_enabled(libinputDevice) == LIBINPUT_CONFIG_DRAG_ENABLED
          )
          ? LIBINPUT_CONFIG_DRAG_ENABLED
          : LIBINPUT_CONFIG_DRAG_DISABLED;
      if (libinput_device_config_tap_set_drag_enabled(libinputDevice, tapDragState) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn(
            "input: failed to apply {} to '{}'",
            hasTapDragOverride ? "input.device.tap_and_drag" : "input.touchpad.tap_and_drag", deviceName(device)
        );
      }
      const bool hasDragLockOverride = override != nullptr && override->dragLock.has_value();
      const std::optional<DragLock>& dragLock = hasDragLockOverride ? override->dragLock : input.touchpad.dragLock;
      enum libinput_config_drag_lock_state dragLockState =
          libinput_device_config_tap_get_default_drag_lock_enabled(libinputDevice);
      if (dragLock) {
        switch (*dragLock) {
        case DragLock::Off:
          dragLockState = LIBINPUT_CONFIG_DRAG_LOCK_DISABLED;
          break;
        case DragLock::Timeout:
          dragLockState = LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_TIMEOUT;
          break;
        case DragLock::Sticky:
          dragLockState = LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_STICKY;
          break;
        }
      }
      if (libinput_device_config_tap_set_drag_lock_enabled(libinputDevice, dragLockState)
          != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        kLog.warn(
            "input: failed to apply {} to '{}'",
            hasDragLockOverride ? "input.device.drag_lock" : "input.touchpad.drag_lock", deviceName(device)
        );
      }
      if ((libinput_device_config_send_events_get_modes(libinputDevice)
           & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE)
          != 0) {
        const auto sendEventsMode = input.touchpad.disableOnExternalMouse.value_or(
                                        libinput_device_config_send_events_get_default_mode(libinputDevice)
                                        == LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE
                                    )
            ? LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE
            : LIBINPUT_CONFIG_SEND_EVENTS_ENABLED;
        if (libinput_device_config_send_events_set_mode(libinputDevice, sendEventsMode)
            != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          kLog.warn("input: failed to apply input.touchpad.disable_on_external_mouse to '{}'", deviceName(device));
        }
      } else if (input.touchpad.disableOnExternalMouse) {
        kLog.warn(
            "input: could not apply input.touchpad.disable_on_external_mouse to '{}': device does not support "
            "disabling on external mouse",
            deviceName(device)
        );
      }
      const bool hasDwtOverride = override != nullptr && override->disableWhileTyping.has_value();
      const std::optional<bool>& dwt =
          hasDwtOverride ? override->disableWhileTyping : input.touchpad.disableWhileTyping;
      const std::string_view dwtSetting =
          hasDwtOverride ? "input.device.disable_while_typing" : "input.touchpad.disable_while_typing";
      if (libinput_device_config_dwt_is_available(libinputDevice)) {
        const auto dwtState =
            dwt.value_or(libinput_device_config_dwt_get_default_enabled(libinputDevice) == LIBINPUT_CONFIG_DWT_ENABLED)
            ? LIBINPUT_CONFIG_DWT_ENABLED
            : LIBINPUT_CONFIG_DWT_DISABLED;
        if (libinput_device_config_dwt_set_enabled(libinputDevice, dwtState) != LIBINPUT_CONFIG_STATUS_SUCCESS) {
          if (dwt) {
            kLog.warn("input: failed to apply {} to '{}'", dwtSetting, deviceName(device));
          } else {
            kLog.warn("input: failed to restore default disable-while-typing for '{}'", deviceName(device));
          }
        }
      } else if (dwt) {
        kLog.warn(
            "input: could not apply {} to '{}': device does not support disable-while-typing", dwtSetting,
            deviceName(device)
        );
      }
      const bool hasTapMapOverride = override != nullptr && override->tapButtonMap.has_value();
      const std::optional<TapButtonMap>& tapButtonMap =
          hasTapMapOverride ? override->tapButtonMap : input.touchpad.tapButtonMap;
      applyTapButtonMap(
          libinputDevice, device, tapButtonMap,
          hasTapMapOverride ? "input.device.tap_button_map" : "input.touchpad.tap_button_map"
      );
    }

    const bool hasClickOverride = override != nullptr && override->clickMethod.has_value();
    const std::optional<ClickMethod> clickMethod = hasClickOverride ? override->clickMethod
        : isTouchpad                                                ? input.touchpad.clickMethod
                                                                    : std::nullopt;
    applyClickMethod(
        libinputDevice, device, clickMethod,
        hasClickOverride ? "input.device.click_method" : "input.touchpad.click_method"
    );

    const std::optional<bool>& naturalScroll = override != nullptr && override->naturalScroll ? override->naturalScroll
        : isTouchpad ? input.touchpad.naturalScroll
                     : input.mouse.naturalScroll;
    applyNaturalScroll(
        libinputDevice, device, naturalScroll,
        override != nullptr && override->naturalScroll ? "input.device.natural_scroll"
            : isTouchpad                               ? "input.touchpad.natural_scroll"
                                                       : "input.mouse.natural_scroll"
    );

    const std::optional<bool>& leftHanded = override != nullptr && override->leftHanded ? override->leftHanded
        : isTouchpad                                                                    ? input.touchpad.leftHanded
                                                                                        : input.mouse.leftHanded;
    applyLeftHanded(
        libinputDevice, device, leftHanded,
        override != nullptr && override->leftHanded ? "input.device.left_handed"
            : isTouchpad                            ? "input.touchpad.left_handed"
                                                    : "input.mouse.left_handed"
    );

    // Button scrolling has no `[input.touchpad]` counterpart: a touchpad only gets it from its own device rule,
    // never from `[input.mouse]`, since claiming a button there would cost the pad its two-finger scrolling.
    const std::optional<uint32_t> scrollButton = override != nullptr && override->scrollButton ? override->scrollButton
        : isTouchpad                                                                           ? std::nullopt
                     : input.mouse.scrollButton;
    const std::optional<bool> scrollButtonLock = override != nullptr && override->scrollButtonLock
        ? override->scrollButtonLock
        : isTouchpad ? std::nullopt
                     : input.mouse.scrollButtonLock;
    applyScrollButton(
        libinputDevice, device, scrollButton, scrollButtonLock,
        override != nullptr && override->scrollButton ? "input.device.scroll_button" : "input.mouse.scroll_button",
        override != nullptr && override->scrollButtonLock ? "input.device.scroll_button_lock"
                                                          : "input.mouse.scroll_button_lock"
    );

    const bool hasMethodOverride = override != nullptr && override->scrollMethod.has_value();
    const bool ruleOwnsScrollButton = override != nullptr && override->scrollButton.has_value();
    const std::optional<ScrollMethod> scrollMethod = hasMethodOverride ? override->scrollMethod
        : ruleOwnsScrollButton                                         ? std::nullopt
        : isTouchpad                                                   ? input.touchpad.scrollMethod
                                                                       : std::nullopt;
    applyScrollMethod(
        libinputDevice, device, scrollMethod,
        hasMethodOverride ? "input.device.scroll_method" : "input.touchpad.scroll_method"
    );

    const std::optional<AccelProfile> accelProfile = override != nullptr && override->accelProfile
        ? override->accelProfile
        : isTouchpad ? input.touchpad.accelProfile
                     : std::optional{input.mouse.accelProfile};
    const std::optional<double> sensitivity = override != nullptr && override->sensitivity ? override->sensitivity
        : isTouchpad                                                                       ? input.touchpad.sensitivity
                     : std::optional{input.mouse.sensitivity};
    applyMouseAcceleration(
        libinputDevice, device, accelProfile, sensitivity,
        override != nullptr && override->accelProfile ? "input.device.accel_profile"
            : isTouchpad                              ? "input.touchpad.accel_profile"
                                                      : "input.mouse.accel_profile",
        override != nullptr && override->sensitivity ? "input.device.sensitivity"
            : isTouchpad                             ? "input.touchpad.sensitivity"
                                                     : "input.mouse.sensitivity"
    );
  }

} // namespace umbriel
