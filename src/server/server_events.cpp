#include "config/change.h"
#include "config/config.h"
#include "config/config_watcher.h"
#include "config/store.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "lock/session_lock.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/background_effect.h"
#include "server/drm_lease.h"
#include "server/ipc.h"
#include "server/overlays.h"
#include "server/server.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    View* viewForToplevel(Server& server, wlr_xdg_toplevel* toplevel) {
      if (toplevel == nullptr) {
        return nullptr;
      }
      for (const auto& entry : server.registry().all()) {
        if (entry->toplevel() == toplevel) {
          return entry.get();
        }
      }
      return nullptr;
    }

    View* viewForSurface(Server& server, wlr_surface* surface) {
      if (surface == nullptr) {
        return nullptr;
      }
      if (View* view = View::fromSurface(surface)) {
        return view;
      }
      wlr_surface* root = wlr_surface_get_root_surface(surface);
      return viewForToplevel(server, wlr_xdg_toplevel_try_from_wlr_surface(root));
    }

    bool sameWaylandClient(const wlr_surface* first, const wlr_surface* second) {
      if (first == nullptr || second == nullptr || first->resource == nullptr || second->resource == nullptr) {
        return false;
      }
      return wl_resource_get_client(first->resource) == wl_resource_get_client(second->resource);
    }

    std::optional<std::string> processEnvironmentValue(pid_t pid, std::string_view name) {
      if (pid <= 0 || name.empty()) {
        return std::nullopt;
      }
      constexpr size_t kMaximumEnvironmentSize = 1024 * 1024;
      std::ifstream stream("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      if (!stream) {
        return std::nullopt;
      }
      std::string environment(kMaximumEnvironmentSize, '\0');
      stream.read(environment.data(), static_cast<std::streamsize>(environment.size()));
      const auto size = static_cast<size_t>(stream.gcount());
      if (size == environment.size()) {
        return std::nullopt;
      }
      environment.resize(size);
      const std::string prefix = std::string(name) + "=";
      size_t offset = 0;
      while (offset < environment.size()) {
        const size_t end = environment.find('\0', offset);
        const size_t length = (end == std::string::npos ? environment.size() : end) - offset;
        const std::string_view entry(environment.data() + offset, length);
        if (entry.starts_with(prefix)) {
          return std::string(entry.substr(prefix.size()));
        }
        if (end == std::string::npos) {
          break;
        }
        offset = end + 1;
      }
      return std::nullopt;
    }

    const char* deviceName(const wlr_input_device* device) {
      return device->name != nullptr ? device->name : "unknown";
    }

    bool outputStateMatchesCurrentBackend(const wlr_output_state& state, const wlr_output& output) {
      if ((state.committed & WLR_OUTPUT_STATE_MODE) != 0) {
        if (state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED) {
          if (state.mode != output.current_mode) {
            return false;
          }
        } else if (
            output.current_mode != nullptr
            || state.custom_mode.width != output.width
            || state.custom_mode.height != output.height
            || state.custom_mode.refresh != output.refresh
        ) {
          return false;
        }
      }
      if ((state.committed & WLR_OUTPUT_STATE_SCALE) != 0
          && wl_fixed_from_double(state.scale) != wl_fixed_from_double(output.scale)) {
        return false;
      }
      if ((state.committed & WLR_OUTPUT_STATE_TRANSFORM) != 0 && state.transform != output.transform) {
        return false;
      }
      const bool adaptiveSyncEnabled = output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      return (state.committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED) == 0
          || state.adaptive_sync_enabled == adaptiveSyncEnabled;
    }

    wlr_xdg_toplevel_decoration_v1_mode resolvedDecorationMode(wlr_xdg_toplevel_decoration_v1* decoration) {
      // Only clients whose connection prefers SSD can see the manager. Honor
      // an explicit request, otherwise keep the server-side preference.
      wlr_xdg_toplevel_decoration_v1_mode mode = decoration->requested_mode;
      if (mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_NONE) {
        mode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
      }
      return mode;
    }

    struct XdgDecorationWatch {
      wlr_xdg_toplevel_decoration_v1* decoration = nullptr;
      wlr_xdg_toplevel_decoration_v1_mode pendingMode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
      wl_listener requestMode{};
      wl_listener surfaceCommit{};
      wl_listener destroy{};
    };

    void clearDecorationCommit(XdgDecorationWatch* watch) {
      if (watch->surfaceCommit.notify == nullptr) {
        return;
      }
      wl_list_remove(&watch->surfaceCommit.link);
      watch->surfaceCommit.notify = nullptr;
    }

    void onDecorationSurfaceCommit(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, surfaceCommit);
      if (watch->decoration == nullptr
          || watch->decoration->toplevel == nullptr
          || !watch->decoration->toplevel->base->initial_commit) {
        return;
      }
      wlr_xdg_toplevel_decoration_v1_set_mode(watch->decoration, watch->pendingMode);
      clearDecorationCommit(watch);
    }

    void applyXdgDecorationMode(XdgDecorationWatch* watch) {
      if (watch == nullptr || watch->decoration == nullptr || watch->decoration->toplevel == nullptr) {
        return;
      }
      wlr_xdg_surface* surface = watch->decoration->toplevel->base;
      if (surface == nullptr) {
        return;
      }
      watch->pendingMode = resolvedDecorationMode(watch->decoration);
      if (View* view = View::fromSurface(surface->surface)) {
        view->setXdgDecorationPreference(watch->pendingMode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
      }
      // set_mode schedules a configure; that asserts unless the xdg_surface is ready.
      if (surface->initialized) {
        clearDecorationCommit(watch);
        wlr_xdg_toplevel_decoration_v1_set_mode(watch->decoration, watch->pendingMode);
        return;
      }
      if (watch->surfaceCommit.notify != nullptr) {
        return;
      }
      watch->surfaceCommit.notify = onDecorationSurfaceCommit;
      wl_signal_add(&surface->surface->events.commit, &watch->surfaceCommit);
    }

    void onDecorationRequestMode(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, requestMode);
      applyXdgDecorationMode(watch);
    }

    void onDecorationDestroy(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (watch->decoration != nullptr) {
        if (watch->decoration->toplevel != nullptr && watch->decoration->toplevel->base != nullptr) {
          if (View* view = View::fromSurface(watch->decoration->toplevel->base->surface)) {
            view->setXdgDecorationPreference(std::nullopt);
          }
        }
        watch->decoration->data = nullptr;
      }
      wl_list_remove(&watch->requestMode.link);
      clearDecorationCommit(watch);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

    struct LegacyDecorationWatch {
      wlr_server_decoration* decoration = nullptr;
      wl_listener mode{};
      wl_listener destroy{};
    };

    void applyLegacyDecorationMode(wlr_server_decoration* decoration) {
      if (View* view = View::fromSurface(decoration->surface)) {
        view->setLegacyDecorationPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
      }
    }

    void onLegacyDecorationMode(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, mode);
      applyLegacyDecorationMode(watch->decoration);
    }

    void onLegacyDecorationDestroy(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (View* view = View::fromSurface(watch->decoration->surface)) {
        view->setLegacyDecorationPreference(std::nullopt);
      }
      wl_list_remove(&watch->mode.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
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

    void applyPointerConfig(wlr_input_device* device) {
      if (!wlr_input_device_is_libinput(device)) {
        return;
      }
      libinput_device* libinputDevice = wlr_libinput_get_device_handle(device);
      if (libinputDevice == nullptr) {
        return;
      }

      const Config::Input& input = config().input;
      const Config::Input::Device* override = input.findDevice(device->name != nullptr ? device->name : "");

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
        if (libinput_device_config_tap_set_drag_enabled(libinputDevice, tapDragState)
            != LIBINPUT_CONFIG_STATUS_SUCCESS) {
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
              dwt.value_or(
                  libinput_device_config_dwt_get_default_enabled(libinputDevice) == LIBINPUT_CONFIG_DWT_ENABLED
              )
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

      const std::optional<bool>& naturalScroll = override != nullptr && override->naturalScroll
          ? override->naturalScroll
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
      const std::optional<uint32_t> scrollButton = override != nullptr && override->scrollButton
          ? override->scrollButton
          : isTouchpad ? std::nullopt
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
          : isTouchpad ? input.touchpad.sensitivity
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

    // A touchscreen is a physical panel, so with no map_to_output it follows the output the device reports, or else
    // the only enabled built-in panel. Two built-in panels are ambiguous and leave the device on the full layout.
    Output* defaultTouchOutput(std::span<const std::unique_ptr<Output>> outputs, const char* reported) {
      Output* builtin = nullptr;
      bool ambiguous = false;
      for (const auto& output : outputs) {
        if (!output->wlr()->enabled) {
          continue;
        }
        const std::string_view name = output->wlr()->name;
        if (reported != nullptr && name == reported) {
          return output.get();
        }
        if (name.starts_with("eDP-") || name.starts_with("LVDS-") || name.starts_with("DSI-")) {
          ambiguous = builtin != nullptr;
          builtin = output.get();
        }
      }
      return ambiguous ? nullptr : builtin;
    }
  } // namespace
  void Server::applyConfig(const ConfigEffects& effects) {
    if (!effects.any()) {
      return;
    }
    // Settle every interaction whose meaning depends on the workspace axis or the
    // layout objects about to be replaced, while those still exist.
    if (effects.workspaceLayout || effects.workspaceInventory || effects.outputState) {
      m_cursor->cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }
    }
    if (effects.effects) {
      reconcileEffectSelections();
    }
    if (effects.animation || effects.effects) {
      effectRegistry().prepare(m_renderer);
    }
    if (effects.effects) {
      // The next frame re-arms the effect timer from the new max_fps.
      for (const auto& output : m_outputs) {
        if (output->effectEligible() > 0) {
          output->scheduleEffectFrame();
        }
      }
    }

    if (effects.sceneBlur) {
      const Config::Appearance::Blur& blur = config().appearance.blur;
      wlr_scene_set_blur_data(
          m_scene, blur.passes, blur.radius, static_cast<float>(blur.noise), static_cast<float>(blur.brightness),
          static_cast<float>(blur.contrast), static_cast<float>(blur.saturation)
      );
      m_backgroundEffect->setBlurAvailable(blur.enabled && blur.clientRequests);
      for (const auto& output : m_outputs) {
        output->markDirty(Dirty::LayerArrange);
      }
    }
    if (effects.input) {
      applyKeyboardConfig();
      for (const auto& pointer : m_pointers) {
        applyPointerConfig(pointer->device);
      }
      for (const auto& tablet : m_tabletDevices) {
        applyTabletConfig(*tablet);
      }
      for (const auto& touch : m_touchDevices) {
        applyTouchConfig(*touch);
      }
      for (const auto& pad : m_tabletPads) {
        applyTabletPadConfig(*pad);
      }
      m_seat->applyConfig();
      m_cursor->applyConfig();
      for (const auto& output : m_outputs) {
        output->applyCursorConfig();
      }
    }
    if (effects.internalUi) {
      markDirty(Dirty::Cheatsheet);
    }
    if (effects.outputState) {
      // A successful output-policy reload is the explicit boundary for
      // temporary output-management choices, including overrides retained for
      // a currently disconnected monitor.
      m_outputEnableOverrides.clear();
      m_deferOutputManagerConfig = true;
      for (const auto& output : m_outputs) {
        (void)output->applyOutputState();
      }
      m_deferOutputManagerConfig = false;
      for (const auto& output : m_outputs) {
        if (output->desktopEnabled()) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != output.get() && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        reassignOutputViews(output.get(), fallback);
      }
      scheduleDisplacedViewRestore();
      updateOutputManagerConfig();
      // A disabled output must not keep keyboard focus: pull it onto a live one.
      refocus();
      // Scale may have changed; every surface must hear about it or scale-aware
      // clients keep mapping input with the stale scale.
      refreshSurfaceScales();
    }
    if (effects.tearingPolicy) {
      for (const auto& output : m_outputs) {
        output->resetTearingState();
      }
    }
    if (effects.directScanoutPolicy) {
      for (const auto& output : m_outputs) {
        output->applyDirectScanoutConfig();
      }
    }
    if (effects.workspaceInventory) {
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->reconcileInventory();
        }
      }
    }
    if (effects.workspaceLayout) {
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->refreshLayouts();
        }
      }
      m_cursor->cancelStaleTiledResize();
    }
    if (effects.viewChrome) {
      for (View* view : sortedEffectViews()) {
        view->refreshConfigChrome();
      }
      // An open menu never commits again, so a blur change would otherwise wait for its next frame.
      Popup::refreshAllBlur();
      // Screen and cursor presets take their palette from [colors] too.
      m_effects.applyOutputEffects();
      markDirty(Dirty::Backdrop);
      if (m_sessionLocked) {
        updateLockBlank();
      }
    }
    if (effects.effects && !effects.viewChrome) {
      for (View* view : sortedEffectViews()) {
        view->applyDynamicRules();
      }
    }
    if (effects.animation && m_scratchpadManager != nullptr) {
      m_scratchpadManager->applyConfig();
    }
    // Scratchpad workspaces are in no output's inventory, so the refreshLayouts pass above does not reach them.
    if ((effects.workspaceLayout || effects.viewChrome) && m_scratchpadManager != nullptr) {
      m_scratchpadManager->refreshLayouts();
    }
    if (effects.layerEffects) {
      for (const auto& layer : m_layerSurfaces) {
        if (layer->mapped()) {
          layer->applyConfig();
        }
      }
    }
    if (effects.dialogAttachment) {
      // Focus moves promote views in the registry, so walk a snapshot.
      std::vector<View*> views;
      views.reserve(m_registry.all().size());
      for (const auto& view : m_registry.all()) {
        views.push_back(view.get());
      }
      for (View* view : views) {
        if (view->mapped()) {
          view->reconcileAttachment();
        }
      }
    }
  }

  void Server::applyKeyboardConfig() {
    xkb_keymap_unref(m_compiledKeymap);
    m_compiledKeymap = nullptr;
    m_surfaceLayouts.clear();
    for (const auto& keyboard : m_keyboards) {
      keyboard->applyConfig();
      if (m_inputCapture != nullptr && !keyboard->virtualDevice()) {
        m_inputCapture->updateKeymap(keyboard->wlr());
      }
      // A rebuilt keymap can gain locks absent from its predecessor. Reapply
      // shared state after the per-device restoration has finished.
      refreshKeyboardLeds();
    }
    if (m_eisInput != nullptr) {
      m_eisInput->applyConfig();
    }
    if (m_keyboardLayoutSource != nullptr) {
      syncKeyboardLayout(m_keyboardLayoutSource);
      notifyKeyboardLayoutIpc();
    }
  }

  xkb_keymap* Server::compileKeymap(const XkbNames& names) {
    if (m_compiledKeymap == nullptr || names != m_compiledKeymapNames) {
      xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
      if (context == nullptr) {
        return nullptr;
      }
      const xkb_rule_names rules{
          .rules = nullptr,
          .model = names.model.empty() ? nullptr : names.model.c_str(),
          .layout = names.layout.empty() ? nullptr : names.layout.c_str(),
          .variant = names.variant.empty() ? nullptr : names.variant.c_str(),
          .options = names.options.empty() ? nullptr : names.options.c_str(),
      };
      xkb_keymap* keymap = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
      xkb_context_unref(context);
      if (keymap == nullptr) {
        return nullptr;
      }
      xkb_keymap_unref(m_compiledKeymap);
      m_compiledKeymap = keymap;
      m_compiledKeymapNames = names;
    }
    return xkb_keymap_ref(m_compiledKeymap);
  }

  bool Server::refreshSystemKeymap() {
    XkbNames names = usesSystemXkbNames(config().input) ? querySystemKeymap() : XkbNames{};
    if (names == m_systemKeymap) {
      return false;
    }
    if (!names.empty()) {
      kLog.info(
          "using the systemd-localed keymap: layout='{}' variant='{}' options='{}' model='{}'", names.layout,
          names.variant, names.options, names.model
      );
    }
    m_systemKeymap = std::move(names);
    return true;
  }

  void Server::handleConfigReload(const ConfigReloadResult& result) {
    if (result.success) {
      if (m_globalShortcuts != nullptr) {
        m_globalShortcuts->refreshConfig();
      }
      const bool systemKeymapChanged = refreshSystemKeymap();
      if (result.change.drm) {
        kLog.warn("DRM configuration changed; restart Umbriel to apply it");
      }
      if (result.change.keybinds) {
        m_bindCooldowns.clear();
        m_pendingReleases.reconcileReleaseBinds(config().keybinds);
      }
      if (result.change.scratchpads && m_scratchpadManager != nullptr) {
        m_scratchpadManager->reconcileConfig();
      }
      if (result.effects.invalidatesOverview()) {
        // A four-finger gesture must not reopen a presentation this close invalidates.
        m_gestures->cancelForLayoutChange();
        m_overview->forceClose();
      }
      applyConfig(result.effects);
      if (result.change.general) {
        fx_renderer_set_nvidia_sync_workaround(m_renderer, config().general.nvidiaSyncWorkaround);
        if (m_xwayland != nullptr) {
          m_xwayland->updatePrimaryOutput();
        }
      }
      if (systemKeymapChanged && !result.effects.input) {
        applyKeyboardConfig();
      }
      if ((result.change.colors || result.change.appearance) && m_ipc != nullptr) {
        m_ipc->notifyThemeChanged();
      }
      const std::string changed = result.change.summary();
      const std::string effects = result.effects.summary();
      kLog.info(
          "config reloaded (sections: {}; effects: {})", changed.empty() ? "none" : changed,
          effects.empty() ? "none" : effects
      );
    }
    showConfigDiagnostics();
    markDirty(Dirty::Cheatsheet);
    if (m_configWatcher != nullptr) {
      m_configWatcher->watch(configWatchPaths());
    }
  }

  // Sends frame callbacks to toplevels off the rendered scene that could not be suspended (see
  // kBackgroundFrameIntervalMs).
  int Server::onBackgroundFrameTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);

    for (const auto& view : self->m_registry.all()) {
      // A presented view gets its callbacks from the outputs that draw it, including the outgoing workspace mid-slide,
      // and a background_render view from its own faster tick. A suspended one gets them only to commit a configure it
      // still owes, such as a resize while hidden.
      if (!view->mapped()
          || view->presented()
          || view->backgroundRender()
          || (view->suspended() && !view->configureOutstanding())) {
        continue;
      }
      view->forEachSurface(
          [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
            wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
          },
          &now
      );
    }

    if (self->m_backgroundFrameTimer != nullptr) {
      wl_event_source_timer_update(self->m_backgroundFrameTimer, kBackgroundFrameIntervalMs);
    }
    return 0;
  }

  namespace {
    // A hidden background_render window's callback interval: its output's refresh period, or 60 Hz when the output
    // reports none (headless and nested outputs).
    int backgroundRenderIntervalMs(const View& view) {
      const Output* output = view.currentOutput();
      const int refreshMhz = output != nullptr ? output->wlr()->refresh : 0;
      if (refreshMhz <= 0) {
        return 16;
      }
      return std::max(1, (1'000'000 + refreshMhz / 2) / refreshMhz);
    }

    bool needsBackgroundRender(const View& view) {
      return view.mapped() && view.backgroundRender() && !view.presented();
    }
  } // namespace

  int Server::onBackgroundRenderTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    for (const auto& view : self->m_registry.all()) {
      if (!needsBackgroundRender(*view)) {
        continue;
      }
      view->forEachSurface(
          [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* userData) {
            wlr_surface_send_frame_done(surface, static_cast<timespec*>(userData));
          },
          &now
      );
    }
    self->armBackgroundRenderTimer();
    return 0;
  }

  void Server::armBackgroundRenderTimer() {
    if (m_backgroundRenderTimer == nullptr) {
      return;
    }
    int interval = 0;
    for (const auto& view : m_registry.all()) {
      if (needsBackgroundRender(*view)) {
        const int candidate = backgroundRenderIntervalMs(*view);
        interval = interval == 0 ? candidate : std::min(interval, candidate);
      }
    }
    // Zero disarms the timer.
    wl_event_source_timer_update(m_backgroundRenderTimer, interval);
  }

  void Server::scheduleSuspensionSync() {
    if (m_stopping || m_suspensionSyncIdle != nullptr) {
      return;
    }
    m_suspensionSyncIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onSuspensionSyncIdle, this);
    if (m_suspensionSyncIdle == nullptr) {
      kLog.error("failed to register suspension sync idle source");
    }
  }

  void Server::onSuspensionSyncIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_suspensionSyncIdle = nullptr;
    for (const auto& view : server->m_registry.all()) {
      view->syncSuspendedState();
    }
    server->armBackgroundRenderTimer();
  }

  bool Server::viewRenderedOffscreen(const View& view) const {
    if (view.backgroundRender() || (m_overview != nullptr && m_overview->presentsLive(&view))) {
      return true;
    }
    return viewCaptured(view);
  }

  bool Server::viewCaptured(const View& view) const {
    return std::ranges::any_of(m_imageCopySessions, [&view](const std::unique_ptr<ImageCopySessionWatch>& watch) {
      return watch->session != nullptr && std::ranges::any_of(view.m_captureSources, [&watch](const auto& capture) {
               return capture->source == watch->session->source;
             });
    });
  }

  int Server::onStartupRulesTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    for (const auto& view : self->m_registry.all()) {
      view->refreshStartupRuleEffects();
    }
    for (const auto& layer : self->m_layerSurfaces) {
      layer->refreshStartupRuleEffects();
    }
    return 0;
  }

  // Fires when the underlying GL context is invalidated (GPU reset, VRAM lost after suspend, driver-detected hang); the
  // renderer must be rebuilt, since GL calls into a dead context do nothing. Defer rebuilding until this signal and the
  // failed render call have both unwound.
  void Server::onRendererLost(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_rendererLost);
    if (self->m_stopping || self->m_rendererRecoveryIdle != nullptr) {
      return;
    }
    self->m_rendererRecoveryIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(self->m_display), onRendererRecoveryIdle, self);
    if (self->m_rendererRecoveryIdle == nullptr) {
      kLog.error("could not defer renderer recovery, terminating");
      self->stop();
    }
  }

  void Server::onRendererRecoveryIdle(void* data) {
    auto* self = static_cast<Server*>(data);
    self->m_rendererRecoveryIdle = nullptr;
    if (!self->m_stopping) {
      self->recreateRenderer();
    }
  }

  void Server::recreateRenderer() {
    kLog.warn("GPU context lost, recreating renderer");

    wlr_renderer* oldRenderer = m_renderer;
    wlr_allocator* oldAllocator = m_allocator;

    wlr_renderer* newRenderer = m_backendManager->createRenderer();
    if (newRenderer == nullptr) {
      kLog.error("could not recreate fx_renderer after GPU reset, terminating");
      stop();
      return;
    }
    wlr_allocator* newAllocator = createAllocator(m_backend, newRenderer);
    if (newAllocator == nullptr) {
      kLog.error("could not recreate allocator after GPU reset, terminating");
      wlr_renderer_destroy(newRenderer);
      stop();
      return;
    }
    if (!m_backendManager->verifyOpenDevices("after renderer recovery")) {
      wlr_allocator_destroy(newAllocator);
      wlr_renderer_destroy(newRenderer);
      kLog.error("renderer recovery opened an excluded GPU, terminating");
      stop();
      return;
    }

    // Rewire the lost signal onto the new renderer BEFORE swapping the pointers so that
    // a second reset during recreation is delivered.
    wl_list_remove(&m_rendererLost.link);
    wl_signal_add(&newRenderer->events.lost, &m_rendererLost);

    for (const auto& output : m_outputs) {
      if (auto* group = output->workspaceGroup()) {
        group->cancelReveal();
      }
    }
    m_renderer = newRenderer;
    m_allocator = newAllocator;
    effectRegistry().prepare(m_renderer);
    // Rebind existing caches before the old renderer invalidates its programs.
    // A frozen clock may deduplicate every subsequent animation tick.
    for (const auto& view : m_registry.all()) {
      if (view->mapped()) {
        view->syncAnimationEffects();
      }
    }
    if (m_overview != nullptr) {
      m_overview->refreshEffectBindings();
    }

    // Point the compositor at the new renderer so clients' shm/dma-buf textures get
    // re-imported on next attach.
    wlr_compositor_set_renderer(m_compositor, newRenderer);

    // Re-init every output's render pipeline with the new renderer/allocator, and force
    // a fresh frame so damage tracking rebuilds from scratch.
    for (const auto& output : m_outputs) {
      wlr_output* wlrOutput = output->wlr();
      wlr_output_init_render(wlrOutput, newAllocator, newRenderer);
      wlr_output_schedule_frame(wlrOutput);
    }

    wlr_allocator_destroy(oldAllocator);
    wlr_renderer_destroy(oldRenderer);

    kLog.info("renderer recreated");
  }

  void
  Server::onProtocolMessage(void* data, wl_protocol_logger_type direction, const wl_protocol_logger_message* message) {
    if (direction != WL_PROTOCOL_LOGGER_REQUEST
        || message == nullptr
        || message->resource == nullptr
        || message->message == nullptr
        || message->arguments_count != 1
        || message->arguments == nullptr) {
      return;
    }
    const char* resourceClass = wl_resource_get_class(message->resource);
    if (resourceClass == nullptr
        || std::string_view(resourceClass) != "xdg_toplevel"
        || std::string_view(message->message->name) != "set_parent") {
      return;
    }

    auto* server = static_cast<Server*>(data);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_from_resource(message->resource);
    if (View* view = viewForToplevel(*server, toplevel)) {
      // wlroots has not handled the request yet, so the raw nullable object is
      // still available even when its toplevel has not mapped.
      view->recordOpeningParentRequest(message->arguments[0].o != nullptr);
    }
  }

  void Server::onNewOutput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newOutput);
    self->addOutput(static_cast<wlr_output*>(data));
  }

  void Server::onNewInput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newInput);
    auto* device = static_cast<wlr_input_device*>(data);
    switch (device->type) {
    case WLR_INPUT_DEVICE_KEYBOARD:
      self->addKeyboard(device);
      break;
    case WLR_INPUT_DEVICE_POINTER:
      self->addPointer(device);
      break;
    case WLR_INPUT_DEVICE_TOUCH:
      self->addTouch(device);
      break;
    case WLR_INPUT_DEVICE_TABLET:
      self->addTablet(device);
      break;
    case WLR_INPUT_DEVICE_TABLET_PAD:
      self->addTabletPad(device);
      break;
    case WLR_INPUT_DEVICE_SWITCH:
      self->addSwitch(device);
      break;
    default:
      break;
    }
    self->updateSeatCapabilities();
  }

  void Server::onNewXdgToplevel(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgToplevel);
    View& view = self->adoptView(std::make_unique<View>(*self, static_cast<wlr_xdg_toplevel*>(data)));
    wlr_server_decoration* decoration = nullptr;
    wl_list_for_each(decoration, &self->m_serverDecorationManager->decorations, link) {
      if (decoration->surface == view.rootSurface()) {
        view.setLegacyDecorationPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
        break;
      }
    }
  }

  View& Server::adoptView(std::unique_ptr<View> view) {
    View& adopted = m_registry.add(std::move(view));
    assignLaunchOriginFromEnvironment(adopted);
    return adopted;
  }

  void Server::onSetXdgToplevelTag(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setXdgToplevelTag);
    const auto* event = static_cast<wlr_xdg_toplevel_tag_manager_v1_set_tag_event*>(data);
    if (View* view = viewForToplevel(*self, event->toplevel)) {
      view->setXdgTag(event->tag != nullptr ? event->tag : "");
    }
  }

  void Server::onNewXdgDialog(wl_listener* /*listener*/, void* data) {
    auto* dialog = static_cast<wlr_xdg_dialog_v1*>(data);
    if (View* view = View::fromSurface(dialog->xdg_toplevel->base->surface)) {
      view->setDialog(dialog);
    }
  }

  void Server::onNewXdgPopup(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgPopup);
    auto* popup = static_cast<wlr_xdg_popup*>(data);
    // Layer-shell popups (and any popup without a parent yet) are handled
    // elsewhere; parent can be null when xdg_shell emits new_popup.
    if (popup->parent == nullptr || wlr_xdg_surface_try_from_wlr_surface(popup->parent) == nullptr) {
      return;
    }
    View* owner = View::fromSurface(popup->parent);
    new Popup(popup, nullptr, owner != nullptr ? owner->captureTree() : nullptr, self);
  }

  void Server::onNewXdgDecoration(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newXdgDecoration);
    auto* decoration = static_cast<wlr_xdg_toplevel_decoration_v1*>(data);
    auto* watch = new XdgDecorationWatch{.decoration = decoration};
    decoration->data = watch;
    watch->requestMode.notify = onDecorationRequestMode;
    wl_signal_add(&decoration->events.request_mode, &watch->requestMode);
    watch->destroy.notify = onDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyXdgDecorationMode(watch);
    (void)self;
  }

  void Server::onNewLegacyDecoration(wl_listener*, void* data) {
    auto* decoration = static_cast<wlr_server_decoration*>(data);
    auto* watch = new LegacyDecorationWatch{.decoration = decoration};
    watch->mode.notify = onLegacyDecorationMode;
    wl_signal_add(&decoration->events.mode, &watch->mode);
    watch->destroy.notify = onLegacyDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyLegacyDecorationMode(decoration);
  }

  void Server::onNewLayerSurface(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newLayerSurface);
    auto surface = std::make_unique<LayerSurface>(*self, static_cast<wlr_layer_surface_v1*>(data));
    if (surface->layerSurface() == nullptr) {
      return;
    }
    self->m_layerSurfaces.push_back(std::move(surface));
    self->scheduleIpcLayersEvent();
  }

  void Server::onNewSessionLock(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newSessionLock);
    self->beginSessionLock(static_cast<wlr_session_lock_v1*>(data));
  }

  void Server::onNewPointerConstraint(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newPointerConstraint);
    self->m_cursor->handleNewConstraint(static_cast<wlr_pointer_constraint_v1*>(data));
  }

  void Server::onNewVirtualKeyboard(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newVirtualKeyboard);
    auto* keyboard = static_cast<wlr_virtual_keyboard_v1*>(data);
    if (keyboard->keyboard.keymap != nullptr) {
      self->addKeyboard(&keyboard->keyboard.base);
      self->updateSeatCapabilities();
      return;
    }

    // Virtual-keyboard creation and keymap upload are separate protocol
    // requests. Do not expose the device until it has a usable map, otherwise
    // wlroots broadcasts a transient no-keymap event to every keyboard client.
    auto* pending = new PendingVirtualKeyboard{
        .server = self,
        .keyboard = &keyboard->keyboard,
    };
    pending->keymap.notify = onPendingVirtualKeyboardKeymap;
    wl_signal_add(&keyboard->keyboard.events.keymap, &pending->keymap);
    pending->destroy.notify = onPendingVirtualKeyboardDestroy;
    wl_signal_add(&keyboard->keyboard.base.events.destroy, &pending->destroy);
  }

  void Server::onPendingVirtualKeyboardKeymap(wl_listener* listener, void* /*data*/) {
    PendingVirtualKeyboard* pending;
    pending = wl_container_of(listener, pending, keymap);
    if (pending->keyboard->keymap == nullptr) {
      return;
    }

    Server* server = pending->server;
    wlr_input_device* device = &pending->keyboard->base;
    destroyPendingVirtualKeyboard(pending);
    server->addKeyboard(device);
    server->updateSeatCapabilities();
  }

  void Server::onPendingVirtualKeyboardDestroy(wl_listener* listener, void* /*data*/) {
    PendingVirtualKeyboard* pending;
    pending = wl_container_of(listener, pending, destroy);
    destroyPendingVirtualKeyboard(pending);
  }

  void Server::destroyPendingVirtualKeyboard(PendingVirtualKeyboard* pending) {
    wl_list_remove(&pending->keymap.link);
    wl_list_remove(&pending->destroy.link);
    delete pending;
  }

  void Server::onNewVirtualPointer(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newVirtualPointer);
    auto* event = static_cast<wlr_virtual_pointer_v1_new_pointer_event*>(data);
    auto* vpointer = event->new_pointer;

    auto device = std::make_unique<VirtualPointerDevice>();
    device->server = self;
    device->vpointer = vpointer;
    device->destroy.notify = onVirtualPointerDestroy;
    wl_resource_add_destroy_listener(vpointer->resource, &device->destroy);

    // Attach to the cursor exactly like a physical pointer (see addPointer), so a virtual pointer runs the same Cursor
    // pipeline: hover, click-to-focus, mouse binds, and interactive move and resize.
    self->m_cursor->attachInputDevice(&vpointer->pointer.base);
    if (event->suggested_output != nullptr) {
      wlr_cursor_map_input_to_output(self->m_cursor->wlr(), &vpointer->pointer.base, event->suggested_output);
    }

    self->m_virtualPointers.push_back(std::move(device));
  }

  void Server::onVirtualPointerDestroy(wl_listener* listener, void* /*data*/) {
    VirtualPointerDevice* device;
    device = wl_container_of(listener, device, destroy);
    // wlr_cursor detaches the device itself when the pointer is destroyed.
    device->server->m_pendingReleases.forgetSource(&device->vpointer->pointer.base);
    wl_list_remove(&device->destroy.link);
    std::erase_if(device->server->m_virtualPointers, [device](const std::unique_ptr<VirtualPointerDevice>& ptr) {
      return ptr.get() == device;
    });
  }

  void Server::onNewIdleInhibitor(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newIdleInhibitor);
    auto* inhibitor = static_cast<wlr_idle_inhibitor_v1*>(data);
    auto* watch = new IdleInhibitorWatch();
    watch->server = self;
    watch->destroy.notify = onIdleInhibitorDestroy;
    wl_signal_add(&inhibitor->events.destroy, &watch->destroy);
    self->updateIdleInhibit();
  }

  void Server::onIdleInhibitorDestroy(wl_listener* listener, void* /*data*/) {
    IdleInhibitorWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    delete watch;
    server->updateIdleInhibit();
  }

  void Server::onNewImageCopySession(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newImageCopySession);
    auto* session = static_cast<wlr_ext_image_copy_capture_session_v1*>(data);
    auto watch = std::make_unique<ImageCopySessionWatch>();
    watch->server = self;
    watch->session = session;
    watch->output = wlr_output_try_from_ext_image_capture_source_v1(session->source);
    watch->destroy.notify = onImageCopySessionDestroy;
    wl_signal_add(&session->events.destroy, &watch->destroy);
    self->m_imageCopySessions.push_back(std::move(watch));
    self->scheduleSuspensionSync();
    self->refreshCaptureRuleEffects(session->source);
    self->refreshScreenCastEffect(self->m_imageCopySessions.back()->output);
  }

  // The session's render lock is released after this signal; the frame it schedules runs from an idle, without it.
  void Server::onImageCopySessionDestroy(wl_listener* listener, void* /*data*/) {
    ImageCopySessionWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wlr_ext_image_capture_source_v1* source = watch->session->source;
    wlr_output* captured = watch->output;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_imageCopySessions, [watch](const std::unique_ptr<ImageCopySessionWatch>& entry) {
      return entry.get() == watch;
    });
    for (const auto& output : server->m_outputs) {
      output->scheduleEffectCaptureRelease();
    }
    server->scheduleSuspensionSync();
    server->refreshCaptureRuleEffects(source);
    server->refreshScreenCastEffect(captured);
  }

  // `effects.screen_cast` follows the sessions on an output source; only that output rebinds.
  void Server::refreshScreenCastEffect(wlr_output* output) {
    Output* target = outputFromWlr(output);
    if (target == nullptr) {
      return;
    }
    const std::string before(target->screenEffectSlot().effectiveName());
    resolveOutputEffect(*target);
    if (target->screenEffectSlot().effectiveName() != before) {
      kLog.debug("{} screen effect '{}' -> '{}'", output->name, before, target->screenEffectSlot().effectiveName());
      target->applyOutputEffects();
    }
  }

  // `match.is_cast_target` follows the sessions on a window's source. Output sources match no view and change nothing.
  // Closing a cast window ends its session from inside ~View, while the registry holds the dying entry as null.
  void Server::refreshCaptureRuleEffects(const wlr_ext_image_capture_source_v1* source) {
    for (const auto& view : m_registry.all()) {
      if (view != nullptr && std::ranges::any_of(view->m_captureSources, [source](const auto& capture) {
            return capture->source == source;
          })) {
        view->refreshStateRuleEffects();
      }
    }
  }

  void Server::onNewShortcutsInhibitor(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newShortcutsInhibitor);
    auto* inhibitor = static_cast<wlr_keyboard_shortcuts_inhibitor_v1*>(data);
    auto watch = std::make_unique<ShortcutsInhibitorWatch>();
    watch->server = self;
    watch->inhibitor = inhibitor;
    watch->destroy.notify = onShortcutsInhibitorDestroy;
    wl_signal_add(&inhibitor->events.destroy, &watch->destroy);
    self->m_shortcutsInhibitors.push_back(std::move(watch));
    self->refreshKeyboardShortcutsInhibitors();
    kLog.debug("keyboard shortcuts inhibitor {}", inhibitor->active ? "activated" : "blocked by window rule");
  }

  void Server::onShortcutsInhibitorDestroy(wl_listener* listener, void* /*data*/) {
    ShortcutsInhibitorWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_shortcutsInhibitors, [watch](const std::unique_ptr<ShortcutsInhibitorWatch>& candidate) {
      return candidate.get() == watch;
    });
    kLog.debug("keyboard shortcuts inhibitor removed");
  }
  void Server::onPointerDestroy(wl_listener* listener, void* /*data*/) {
    PointerDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    server->m_pendingReleases.forgetSource(watch->device);
    if (server->m_inputCapture != nullptr) {
      server->m_inputCapture->forgetAbsoluteDevice(watch->device);
      if ((server->m_inputCapture->capabilities() & 2U) != 0) {
        server->m_inputCapture->suspend();
      }
    }
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_pointers, [watch](const std::unique_ptr<PointerDevice>& pointer) {
      return pointer.get() == watch;
    });
  }

  void Server::onRequestActivate(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_requestActivate);
    auto* event = static_cast<wlr_xdg_activation_v1_request_activate_event*>(data);
    wlr_xdg_activation_token_v1* token = event->token;
    const char* tokenName = token != nullptr ? wlr_xdg_activation_token_v1_get_name(token) : nullptr;
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    const bool trusted = watch != nullptr && (watch->compositorIssued || watch->inputBacked);
    const auto age = watch != nullptr
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count()
        : -1;
    View* source = token != nullptr ? viewForSurface(*self, token->surface) : nullptr;
    View* target = viewForSurface(*self, event->surface);
    Workspace* targetWorkspace = target != nullptr ? target->workspace() : nullptr;
    const bool targetKeyboardFocused = self->m_seat != nullptr
        && self->m_seat->wlr()->keyboard_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->m_seat->wlr()->keyboard_state.focused_surface)
            == wlr_surface_get_root_surface(event->surface);
    const bool targetPointerFocused = self->m_seat != nullptr
        && self->m_seat->wlr()->pointer_state.focused_surface != nullptr
        && wlr_surface_get_root_surface(self->m_seat->wlr()->pointer_state.focused_surface)
            == wlr_surface_get_root_surface(event->surface);
    kLog.debug(
        "xdg-activation activate token='{}' age_ms={} serial={} seat={} source_surface={} source_pid={} "
        "source_app_id='{}' app_id_hint='{}' target_surface={} target_pid={} target_app_id='{}' mapped={} "
        "visible={} keyboard_focused={} pointer_focused={} workspace='{}' workspace_active={} other_workspace={} "
        "locked={}",
        tokenName != nullptr ? tokenName : "<unknown>", age, token != nullptr ? token->serial : 0,
        static_cast<const void*>(token != nullptr ? token->seat : nullptr),
        static_cast<const void*>(token != nullptr ? token->surface : nullptr),
        surfaceClientPid(token != nullptr ? token->surface : nullptr),
        source != nullptr && source->appId() != nullptr ? source->appId() : "",
        token != nullptr && token->app_id != nullptr ? token->app_id : "", static_cast<const void*>(event->surface),
        surfaceClientPid(event->surface), target != nullptr && target->appId() != nullptr ? target->appId() : "",
        target != nullptr && target->mapped(), target != nullptr && target->onActiveWorkspace(), targetKeyboardFocused,
        targetPointerFocused, targetWorkspace != nullptr ? targetWorkspace->name() : "",
        targetWorkspace != nullptr && targetWorkspace->active(),
        targetWorkspace != nullptr && !targetWorkspace->active(), self->m_sessionLocked
    );
    bool launchStartup = false;
    if (target != nullptr && token != nullptr) {
      const bool assigned = self->claimLaunchOrigin(*target, token);
      const bool associated = tokenName != nullptr && target->consumeLaunchActivation(tokenName);
      launchStartup = assigned || associated;
    }
    if (launchStartup && target != nullptr && !target->mapped()) {
      target->deferActivation(trusted);
      kLog.debug(
          "xdg-activation startup placement target_app_id='{}' mapped={} action=defer",
          target != nullptr && target->appId() != nullptr ? target->appId() : "", target != nullptr && target->mapped()
      );
      return;
    }
    if (self->m_sessionLocked) {
      return;
    }

    wlr_surface* root = wlr_surface_get_root_surface(event->surface);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(root);
    if (toplevel == nullptr) {
      return;
    }

    for (const auto& entry : self->m_registry.all()) {
      if (entry->toplevel() == toplevel) {
        const std::optional<bool> rulePolicy = entry->resolvedRules().focusOnActivate;
        const bool focusOnActivate = rulePolicy.value_or(trusted || config().general.focusOnActivate);
        Output* preferredOutput = self->outputFromWlr(self->preferredOutput());
        Workspace* preferredWorkspace = preferredOutput != nullptr && preferredOutput->workspaceGroup() != nullptr
            ? preferredOutput->workspaceGroup()->active()
            : nullptr;
        const bool launchAway = launchStartup
            && (self->m_scratchpadManager != nullptr && self->m_scratchpadManager->contains(entry.get())
                    ? self->m_scratchpadManager->activeOn(preferredOutput)
                        != self->m_scratchpadManager->nameFor(entry.get())
                    : entry->workspace() != preferredWorkspace);
        const bool alreadyFocused = entry->activated();
        kLog.debug(
            "xdg-activation policy target_app_id='{}' trusted={} compositor_issued={} input_backed={} mapped={} "
            "focus_on_activate={} already_focused={} action={}",
            entry->appId() != nullptr ? entry->appId() : "", trusted, watch != nullptr && watch->compositorIssued,
            watch != nullptr && watch->inputBacked, entry->mapped(), focusOnActivate, alreadyFocused,
            alreadyFocused ? "none"
                           : (entry->mapped() ? (focusOnActivate && !launchAway ? "focus" : "urgent") : "defer")
        );
        if (alreadyFocused) {
          entry->setUrgent(false);
        } else if (!entry->mapped()) {
          entry->deferActivation(trusted);
        } else if (focusOnActivate && !launchAway) {
          self->focusView(entry.get(), FocusReason::XdgActivation);
        } else {
          entry->setUrgent(true);
        }
        return;
      }
    }
  }

  void Server::onNewActivationToken(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newActivationToken);
    auto* token = static_cast<wlr_xdg_activation_token_v1*>(data);
    self->trackActivationToken(token, false);

    View* source = viewForSurface(*self, token->surface);
    const char* tokenName = wlr_xdg_activation_token_v1_get_name(token);
    kLog.debug(
        "xdg-activation token token='{}' serial={} seat={} source_surface={} source_pid={} source_app_id='{}' "
        "app_id_hint='{}' source_mapped={} source_visible={} source_keyboard_focused={} source_pointer_focused={}",
        tokenName != nullptr ? tokenName : "<unknown>", token->serial, static_cast<const void*>(token->seat),
        static_cast<const void*>(token->surface), surfaceClientPid(token->surface),
        source != nullptr && source->appId() != nullptr ? source->appId() : "",
        token->app_id != nullptr ? token->app_id : "", source != nullptr && source->mapped(),
        source != nullptr && source->onActiveWorkspace(),
        source != nullptr
            && self->m_seat != nullptr
            && self->m_seat->wlr()->keyboard_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->m_seat->wlr()->keyboard_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface),
        source != nullptr
            && self->m_seat != nullptr
            && self->m_seat->wlr()->pointer_state.focused_surface != nullptr
            && wlr_surface_get_root_surface(self->m_seat->wlr()->pointer_state.focused_surface)
                == wlr_surface_get_root_surface(token->surface)
    );
  }

  void Server::trackActivationToken(
      wlr_xdg_activation_token_v1* token, bool compositorIssued, pid_t launchPid, bool launchFloating
  ) {
    auto* watch = new ActivationTokenWatch();
    watch->server = this;
    watch->createdAt = std::chrono::steady_clock::now();
    watch->compositorIssued = compositorIssued;
    watch->launchPid = launchPid;
    watch->launchFloating = launchFloating;
    watch->inputBacked = !compositorIssued && token->seat != nullptr && token->surface != nullptr;
    watch->pointerBacked = watch->inputBacked && token->seat->pointer_state.grab_serial == token->serial;
    if (const char* tokenName = wlr_xdg_activation_token_v1_get_name(token)) {
      watch->tokenName = tokenName;
    }

    Workspace* launchWorkspace = nullptr;
    if (compositorIssued) {
      if (Output* output = outputFromWlr(preferredOutput()); output != nullptr && output->workspaceGroup() != nullptr) {
        launchWorkspace = output->workspaceGroup()->active();
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->activeOn(output);
        }
      }
    } else if (watch->inputBacked) {
      if (View* source = viewForSurface(*this, token->surface); source != nullptr) {
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->nameFor(source);
        }
        launchWorkspace = source->workspace();
        // A scratchpad window's launch returns to the workspace under the pad, as its own windows do.
        if (source->pinned() || launchWorkspace == nullptr || launchWorkspace->scratchpad()) {
          if (Output* output = source->currentOutput(); output != nullptr && output->workspaceGroup() != nullptr) {
            launchWorkspace = output->workspaceGroup()->active();
          }
        }
      } else if (
          LayerSurface* source = LayerSurface::fromSurface(token->surface);
          source != nullptr && source->output() != nullptr && source->output()->workspaceGroup() != nullptr
      ) {
        launchWorkspace = source->output()->workspaceGroup()->active();
        if (m_scratchpadManager != nullptr) {
          watch->launchScratchpad = m_scratchpadManager->activeOn(source->output());
        }
      }
    }
    if (launchWorkspace != nullptr && launchWorkspace->group() != nullptr) {
      watch->launchWorkspace = launchWorkspace->reserveForLaunch();
      watch->launchWorkspaceId = launchWorkspace->id();
      if (Output* output = launchWorkspace->group()->output(); output != nullptr && output->wlr()->name != nullptr) {
        watch->launchOutputName = output->wlr()->name;
      }
    }
    watch->destroy.notify = onActivationTokenDestroy;
    wl_signal_add(&token->events.destroy, &watch->destroy);
    token->data = watch;
  }

  bool Server::claimLaunchOrigin(View& view, wlr_xdg_activation_token_v1* token) {
    auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || watch->launchClaimed || watch->launchWorkspace == nullptr) {
      return false;
    }
    watch->launchClaimed = true;
    std::shared_ptr<WorkspaceLaunchAnchor> launchWorkspace = watch->launchWorkspace;
    Workspace* workspace = launchWorkspace->workspace;
    WorkspaceGroup* sourceGroup = workspace != nullptr ? workspace->group() : nullptr;
    WorkspaceGroup* targetGroup = sourceGroup;
    std::string launchOutputName = watch->launchOutputName;
    std::string launchWorkspaceId = watch->launchWorkspaceId;
    bool pointerDrop = false;
    if (watch->launchScratchpad.empty()
        && watch->pointerBacked
        && sameWaylandClient(token->surface, view.rootSurface())) {
      Output* output = outputFromWlr(preferredOutput());
      Workspace* pointerWorkspace =
          output != nullptr && output->workspaceGroup() != nullptr ? output->workspaceGroup()->active() : nullptr;
      if (pointerWorkspace != nullptr
          && pointerWorkspace->group() != nullptr
          && pointerWorkspace->group() != sourceGroup) {
        launchWorkspace = pointerWorkspace->reserveForLaunch();
        workspace = pointerWorkspace;
        targetGroup = pointerWorkspace->group();
        launchWorkspaceId = pointerWorkspace->id();
        launchOutputName = output->wlr()->name != nullptr ? output->wlr()->name : "";
        pointerDrop = true;
      }
    }
    const char* tokenName = wlr_xdg_activation_token_v1_get_name(token);
    uint32_t timeoutMsec = 0;
    if (token->activation != nullptr && token->activation->token_timeout_msec > 0) {
      const auto age =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - watch->createdAt)
              .count();
      const uint32_t configured = token->activation->token_timeout_msec;
      timeoutMsec = age >= 0 && static_cast<uint64_t>(age) < configured ? configured - static_cast<uint32_t>(age) : 1;
    }
    const bool assigned = workspace != nullptr
        && tokenName != nullptr
        && view.assignLaunchOrigin(
            tokenName, std::move(launchWorkspace), timeoutMsec, watch->launchScratchpad, watch->launchFloating
        );
    watch->launchWorkspace.reset();
    if (sourceGroup != nullptr && !m_stopping) {
      sourceGroup->reconcileDynamic();
    }
    if (targetGroup != nullptr && targetGroup != sourceGroup && !m_stopping) {
      targetGroup->reconcileDynamic();
    }
    kLog.debug(
        "launch placement token='{}' output='{}' workspace='{}' scratchpad='{}' floating={} target_app_id='{}' "
        "pointer_drop={} assigned={}",
        tokenName != nullptr ? tokenName : "<unknown>", launchOutputName, launchWorkspaceId, watch->launchScratchpad,
        watch->launchFloating, view.appId() != nullptr ? view.appId() : "", pointerDrop, assigned
    );
    return assigned;
  }

  void Server::assignLaunchOriginFromEnvironment(View& view) {
    if (m_xdgActivation == nullptr || view.pid() <= 0) {
      return;
    }
    const std::optional<std::string> tokenName = processEnvironmentValue(view.pid(), kLaunchTokenEnvironment);
    if (!tokenName || tokenName->empty()) {
      return;
    }
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, tokenName->c_str());
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    if (watch == nullptr || !watch->compositorIssued) {
      return;
    }
    claimLaunchOrigin(view, token);
  }

  void Server::completeIpcLaunch(std::string_view tokenName, pid_t pid) {
    if (m_xdgActivation == nullptr || tokenName.empty() || pid <= 0) {
      return;
    }
    const std::string name(tokenName);
    wlr_xdg_activation_token_v1* token = wlr_xdg_activation_v1_find_token(m_xdgActivation, name.c_str());
    const auto* watch = token != nullptr ? static_cast<ActivationTokenWatch*>(token->data) : nullptr;
    // A CLI helper inside a launch script must leave the script's application placement intact.
    if (watch != nullptr && watch->compositorIssued && !watch->launchClaimed && watch->launchPid == pid) {
      wlr_xdg_activation_token_v1_destroy(token);
    }
  }

  void Server::onActivationTokenDestroy(wl_listener* listener, void* /*data*/) {
    ActivationTokenWatch* watch;
    watch = wl_container_of(listener, watch, destroy);
    Workspace* workspace = watch->launchWorkspace != nullptr ? watch->launchWorkspace->workspace : nullptr;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    Server* server = watch->server;
    const std::string tokenName = watch->tokenName;
    watch->launchWorkspace.reset();
    wl_list_remove(&watch->destroy.link);
    delete watch;
    if (server != nullptr && !tokenName.empty()) {
      for (const auto& entry : server->m_registry.all()) {
        if (entry->cancelLaunchOrigin(tokenName)) {
          break;
        }
      }
    }
    if (group != nullptr && server != nullptr && !server->m_stopping) {
      group->reconcileDynamic();
    }
  }

  void Server::onWorkspaceCommit(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_workspaceCommit);
    self->handleWorkspaceCommit(data);
  }

  void Server::onSetGamma(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setGamma);
    auto* event = static_cast<wlr_gamma_control_manager_v1_set_gamma_event*>(data);
    if (Output* out = self->outputFromWlr(event->output)) {
      out->onGammaChanged(event->control);
    }
  }

  void Server::handleWorkspaceCommit(void* data) {
    auto* event = static_cast<wlr_ext_workspace_v1_commit_event*>(data);
    wlr_ext_workspace_v1_request* request = nullptr;
    wl_list_for_each(request, event->requests, link) {
      switch (request->type) {
      case WLR_EXT_WORKSPACE_V1_REQUEST_CREATE_WORKSPACE: {
        WorkspaceGroup* group = workspaceGroupFromHandle(request->create_workspace.group);
        if (group != nullptr) {
          group->createWorkspace(request->create_workspace.name);
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE: {
        if (Workspace* workspace = workspaceFromHandle(request->activate.workspace)) {
          workspace->group()->activate(workspace);
          refocus(workspace->group()->output());
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_DEACTIVATE: {
        if (Workspace* workspace = workspaceFromHandle(request->deactivate.workspace)) {
          workspace->group()->deactivate(workspace);
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_ASSIGN:
        // Workspaces stay bound to their output group.
        break;
      case WLR_EXT_WORKSPACE_V1_REQUEST_REMOVE:
        break;
      }
    }
  }

  Workspace* Server::workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const {
    if (handle == nullptr || handle->data == nullptr) {
      return nullptr;
    }
    auto* workspace = static_cast<Workspace*>(handle->data);
    return workspace->group()->workspaceFromHandle(handle);
  }

  WorkspaceGroup* Server::workspaceGroupFromHandle(wlr_ext_workspace_group_handle_v1* handle) const {
    if (handle == nullptr || handle->data == nullptr) {
      return nullptr;
    }
    return static_cast<WorkspaceGroup*>(handle->data);
  }

  void Server::updateIdleInhibit() {
    bool inhibited = false;
    wlr_idle_inhibitor_v1* inhibitor;
    wl_list_for_each(inhibitor, &m_idleInhibitManager->inhibitors, link) {
      wlr_surface* root = wlr_surface_get_root_surface(inhibitor->surface);
      if (root == nullptr) {
        continue;
      }

      if (m_sessionLocked) {
        wlr_session_lock_surface_v1* lockSurface = wlr_session_lock_surface_v1_try_from_wlr_surface(root);
        inhibited =
            lockSurface != nullptr && root->mapped && lockSurface->output != nullptr && lockSurface->output->enabled;
      } else if (View* view = View::fromSurface(root)) {
        int x = 0;
        int y = 0;
        inhibited = view->mapped() && wlr_scene_node_coords(&view->sceneTree()->node, &x, &y);
      } else if (wlr_layer_surface_v1* wlrLayer = wlr_layer_surface_v1_try_from_wlr_surface(root)) {
        auto* layer = static_cast<LayerSurface*>(wlrLayer->data);
        Output* output = layer != nullptr ? layer->output() : nullptr;
        int x = 0;
        int y = 0;
        inhibited = layer != nullptr
            && layer->mapped()
            && output != nullptr
            && output->wlr()->enabled
            && wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
      }

      if (inhibited) {
        break;
      }
    }
    if (inhibited != m_idleInhibited) {
      m_idleInhibited = inhibited;
      kLog.debug("idle {}", inhibited ? "inhibited" : "no longer inhibited");
    }
    wlr_idle_notifier_v1_set_inhibited(m_idleNotifier, inhibited);
  }

  void Server::notifyIdleActivity() { wlr_idle_notifier_v1_notify_activity(m_idleNotifier, m_seat->wlr()); }

  void Server::notifyInputActivity() {
    wakeDpmsOutputs();
    notifyIdleActivity();
  }

  void Server::wakeDpmsOutputs() {
    const bool anyPowered = std::ranges::any_of(m_outputs, [](const std::unique_ptr<Output>& output) {
      return output->desktopEnabled() && !output->dpmsOff();
    });
    if (anyPowered) {
      return;
    }
    for (const auto& output : m_outputs) {
      if (output->dpmsOff()) {
        (void)output->setPowered(true);
      }
    }
  }

  void Server::beginSessionLock(wlr_session_lock_v1* lock) {
    m_permissions->failGlobalShortcuts();
    if (m_globalShortcuts != nullptr) {
      m_globalShortcuts->suspend();
    }
    if (m_inputCapture != nullptr) {
      m_inputCapture->suspend();
    }
    if (m_permissions->captureApprovalPending()) {
      m_permissions->dismissConfirmation();
    }
    if (m_sessionLock != nullptr) {
      kLog.info("denying session lock; one is already active");
      wlr_session_lock_v1_destroy(lock);
      return;
    }

    m_sessionLock = std::make_unique<SessionLock>(*this, lock);
    updateDrmLeaseState();
    m_sessionLock->start();
  }

  void Server::activateSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }

    if (!m_sessionLocked) {
      m_lockFocusOutput.clear();
      if (View* focused = View::fromSurface(m_seat->wlr()->keyboard_state.focused_surface)) {
        if (Workspace* workspace = focused->workspace(); workspace != nullptr && workspace->group() != nullptr) {
          if (const Output* output = workspace->group()->output(); output != nullptr) {
            m_lockFocusOutput = output->wlr()->name;
          }
        }
      }

      m_permissions->dismissConfirmation();
      if (m_inputCapture != nullptr) {
        m_inputCapture->suspend();
      }
      if (m_globalShortcuts != nullptr) {
        m_globalShortcuts->suspend();
      }
      if (m_eisInput != nullptr) {
        m_eisInput->setSessionLocked(true);
      }
      m_sessionLocked = true;
      m_effects.setSuspended(true);
      m_effects.applyOutputEffects();
      m_overview->forceClose();
      m_overlays->hideForLock();
      m_cursor->resetMode();
      m_cursor->clearConstraint();
      clearNormalFocus();
      updateIdleInhibit();
    }

    updateLockBlank();
    setLockBlankEnabled(true);
    m_sceneRoots->raiseLock();
  }

  void Server::unlockSession() {
    m_sessionLocked = false;
    if (m_eisInput != nullptr) {
      m_eisInput->setSessionLocked(false);
    }
    m_effects.setSuspended(false);
    m_effects.applyOutputEffects();
    for (const auto& output : m_outputs) {
      if (output->effectEligible() > 0) {
        output->scheduleEffectFrame();
      }
    }
    updateIdleInhibit();
    setLockBlankEnabled(false);
    // The cursor need not sit on the output that had focus, so restore the
    // remembered one. refocus() then keeps that output's active workspace, which
    // is what makes unlocking on an empty workspace stay there.
    Output* output = m_lockFocusOutput.empty() ? nullptr : outputFromName(m_lockFocusOutput);
    m_lockFocusOutput.clear();
    refocus(output);
  }

  void Server::removeSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }
    m_sessionLock.reset();
    updateDrmLeaseState();
    if (!m_sessionLocked) {
      m_sceneRoots->setEnabled(SceneRoot::Lock, false);
    }
  }

  void Server::setLockBlankEnabled(bool enabled) {
    m_sceneRoots->setEnabled(SceneRoot::Lock, enabled);
    wlr_scene_node_set_enabled(&m_lockBlank->node, enabled);
    if (enabled) {
      m_sceneRoots->raiseLock();
    }
  }

  // Security boundary: never defer this through Dirty. One stale frame can
  // expose content that the lock exists to hide.
  void Server::updateLockBlank() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputLayout, nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect_set_color(m_lockBlank, color.data());
    wlr_scene_rect_set_size(m_lockBlank, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_lockBlank->node, layoutBox.x, layoutBox.y);
  }

  void Server::updateBackdrop() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputLayout, nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());
    wlr_scene_rect_set_color(m_backdrop, config().colors.backdrop.data());
    wlr_scene_rect_set_size(m_backdrop, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_backdrop->node, layoutBox.x, layoutBox.y);
    for (const auto& output : m_outputs) {
      output->markBlurBackgroundDirty();
    }
  }

  void Server::addOutput(wlr_output* output) {
    if (output->non_desktop) {
      if (m_drmLeaseManager == nullptr || !m_drmLeaseManager->offerOutput(output)) {
        kLog.warn("non-desktop output {} is unavailable for DRM leasing", output->name);
      }
      return;
    }
    if (!m_pendingOutputName.empty()) {
      // Before the Output exists: adding it to the layout advertises the name to clients, and it cannot change after.
      wlr_output_set_name(output, m_pendingOutputName.c_str());
    }
    m_outputs.push_back(std::make_unique<Output>(*this, output));
    scheduleDisplacedViewRestore();
    markDirty(Dirty::Backdrop | Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
    if (m_sessionLocked) {
      updateLockBlank();
      m_sceneRoots->raiseLock();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    refreshSurfaceScales();
  }

  void Server::addKeyboard(wlr_input_device* device) {
    wlr_seat* seat = m_seat->wlr();
    const bool seatHasKeyboard = wlr_seat_get_keyboard(seat) != nullptr;
    auto entry = std::make_unique<Keyboard>(*this, device);
    Keyboard* keyboard = entry.get();
    m_keyboards.push_back(std::move(entry));

    if (!keyboard->virtualDevice()) {
      if (m_keyboardLayoutSource == nullptr) {
        m_keyboardLayoutSource = keyboard;
      } else {
        keyboard->syncLayoutFrom(*m_keyboardLayoutSource);
      }
      notifyKeyboardLayoutIpc();
    }

    // Pending virtual keyboards are promoted only after their first keymap.
    // Keep the same guard for physical-keymap setup failures so wlroots never
    // broadcasts a transient no-keymap event from this path.
    if (!seatHasKeyboard && keyboard->wlr()->keymap != nullptr) {
      wlr_seat_set_keyboard(seat, keyboard->wlr());
    }
    m_keyboardLeds->add(keyboard->wlr(), keyboard->virtualDevice(), config().input.keyboard.numlockToggle);
    if (m_globalShortcuts != nullptr) {
      for (size_t index = 0; index < keyboard->wlr()->num_keycodes; ++index) {
        m_globalShortcuts->observeKey(keyboard, keyboard->wlr()->keycodes[index], 0, true);
      }
    }
    if (m_inputCapture != nullptr && !keyboard->virtualDevice()) {
      m_inputCapture->addKeyboard(keyboard->wlr());
    }
  }

  bool Server::cycleKeyboardLayout() {
    if (m_keyboardLayoutSource != nullptr && m_keyboardLayoutSource->cycleLayout()) {
      return true;
    }
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != m_keyboardLayoutSource && keyboard->cycleLayout()) {
        return true;
      }
    }
    return false;
  }

  void Server::syncKeyboardLayout(Keyboard* source) {
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != source) {
        keyboard->syncLayoutFrom(*source);
      }
    }
  }

  void Server::keyboardLayoutChanged(Keyboard* origin) {
    m_keyboardLayoutSource = origin;
    syncKeyboardLayout(origin);
    notifyKeyboardLayoutIpc();
  }

  std::optional<Server::KeyboardLayoutState> Server::keyboardLayoutState() const {
    const Keyboard* source = m_keyboardLayoutSource;
    auto usable = [](const Keyboard* keyboard) {
      return keyboard != nullptr
          && !keyboard->virtualDevice()
          && keyboard->wlr()->keymap != nullptr
          && keyboard->wlr()->xkb_state != nullptr;
    };
    if (!usable(source)) {
      source = nullptr;
      for (const auto& keyboard : m_keyboards) {
        if (usable(keyboard.get())) {
          source = keyboard.get();
          break;
        }
      }
    }
    if (source == nullptr) {
      return std::nullopt;
    }

    wlr_keyboard* wlrKeyboard = source->wlr();
    KeyboardLayoutState state;
    const xkb_layout_index_t count = xkb_keymap_num_layouts(wlrKeyboard->keymap);
    state.names.reserve(count);
    for (xkb_layout_index_t i = 0; i < count; ++i) {
      const char* name = xkb_keymap_layout_get_name(wlrKeyboard->keymap, i);
      state.names.emplace_back(name != nullptr ? name : "");
    }
    state.currentIndex = xkb_state_serialize_layout(wlrKeyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    return state;
  }

  void Server::notifyKeyboardLayoutIpc() {
    if (m_ipc != nullptr) {
      m_ipc->notifyKeyboardLayoutChanged();
    }
  }

  void Server::notifyOverviewChanged() {
    if (m_ipc != nullptr) {
      m_ipc->notifyOverviewChanged();
    }
  }

  void Server::notifySubmapChanged() {
    if (m_ipc != nullptr) {
      m_ipc->notifySubmapChanged();
    }
  }

  void Server::scheduleIpcWindowsEvent() {
    if (m_ipc != nullptr) {
      m_ipc->notifyWindowsChanged();
    }
  }

  void Server::scheduleIpcWorkspacesEvent() {
    // Outputs report their active workspace and focus, which move with the workspace list.
    scheduleIpcOutputsEvent();
    if (m_ipc != nullptr) {
      m_ipc->notifyWorkspacesChanged();
    }
  }

  void Server::scheduleIpcLayersEvent() {
    if (m_ipc != nullptr) {
      m_ipc->notifyLayersChanged();
    }
  }

  void Server::scheduleIpcOutputsEvent() {
    if (m_ipc != nullptr) {
      m_ipc->notifyOutputsChanged();
    }
  }

  void Server::onLayerKeyboardFocusChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_layerKeyboardFocusChange);
    self->scheduleIpcLayersEvent();
  }

  void Server::addPointer(wlr_input_device* device) {
    auto pointer = std::make_unique<PointerDevice>();
    pointer->server = this;
    pointer->device = device;
    pointer->destroy.notify = onPointerDestroy;
    wl_signal_add(&device->events.destroy, &pointer->destroy);
    applyPointerConfig(device);
    m_cursor->attachInputDevice(device);
    m_pointers.push_back(std::move(pointer));
  }

  void Server::addTouch(wlr_input_device* device) {
    auto touch = std::make_unique<TouchDevice>();
    touch->server = this;
    touch->device = device;
    touch->destroy.notify = onTouchDestroy;
    wl_signal_add(&device->events.destroy, &touch->destroy);
    m_cursor->attachInputDevice(device);
    applyTouchConfig(*touch);
    m_touchDevices.push_back(std::move(touch));
    kLog.info("input: added touch device '{}'", deviceName(device));
  }

  void Server::onTouchDestroy(wl_listener* listener, void* /*data*/) {
    TouchDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(server->m_touchDevices, [watch](const std::unique_ptr<TouchDevice>& entry) {
      return entry.get() == watch;
    });
    server->updateSeatCapabilities();
  }

  void Server::addSwitch(wlr_input_device* device) {
    auto entry = std::make_unique<SwitchDevice>();
    entry->server = this;
    entry->device = device;
    if (wlr_input_device_is_libinput(device) != 0) {
      if (libinput_device* handle = wlr_libinput_get_device_handle(device);
          handle != nullptr && libinput_device_switch_has_switch(handle, LIBINPUT_SWITCH_LID) == 1) {
        // libinput defines OFF as the initial logical state and emits no event
        // to confirm it. Its queued initial ON event, when present, is handled
        // before the event loop reaches the reconciliation idle callback.
        entry->lidSource = m_lidState.addSource(LidState::Open);
      }
    }
    entry->destroy.notify = onSwitchDestroy;
    wl_signal_add(&device->events.destroy, &entry->destroy);
    entry->toggle.notify = onSwitchToggle;
    wl_signal_add(&wlr_switch_from_input_device(device)->events.toggle, &entry->toggle);
    const bool tracksLid = entry->lidSource.has_value();
    m_switchDevices.push_back(std::move(entry));
    if (tracksLid) {
      scheduleLidStateReconcile();
    }
    kLog.info("input: added switch device '{}'", deviceName(device));
  }

  void Server::onSwitchDestroy(wl_listener* listener, void* /*data*/) {
    SwitchDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    wl_list_remove(&watch->toggle.link);
    if (watch->lidSource) {
      server->m_lidState.removeSource(*watch->lidSource);
      server->scheduleLidStateReconcile();
    }
    std::erase_if(server->m_switchDevices, [watch](const std::unique_ptr<SwitchDevice>& entry) {
      return entry.get() == watch;
    });
  }

  void Server::onSwitchToggle(wl_listener* listener, void* data) {
    SwitchDevice* watch;
    watch = wl_container_of(listener, watch, toggle);
    const auto* event = static_cast<wlr_switch_toggle_event*>(data);
    if (event->switch_type != WLR_SWITCH_TYPE_LID) {
      return;
    }
    Server* server = watch->server;
    const LidState state = event->switch_state == WLR_SWITCH_STATE_ON ? LidState::Closed : LidState::Open;
    if (watch->lidSource) {
      server->m_lidState.updateSource(*watch->lidSource, state);
    } else {
      // Non-libinput switch devices have no capability query. Their first LID
      // event proves that they are a logical lid source.
      watch->lidSource = server->m_lidState.addSource(state);
    }
    server->scheduleLidStateReconcile();
  }

  void Server::scheduleLidStateReconcile() {
    if (m_stopping || m_lidStateReconcileIdle != nullptr) {
      return;
    }
    m_lidStateReconcileIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onLidStateReconcileIdle, this);
    if (m_lidStateReconcileIdle == nullptr) {
      kLog.error("failed to register lid-state reconciliation idle source");
    }
  }

  void Server::onLidStateReconcileIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_lidStateReconcileIdle = nullptr;
    server->reconcileLidState();
  }

  void Server::reconcileLidState() {
    const std::optional<LidState> transition = m_lidState.takeTransition();
    if (!transition) {
      return;
    }
    if (*transition == LidState::Closed) {
      kLog.info("lid closed");
      if (!config().events.lidClose.empty()) {
        spawn(config().events.lidClose.c_str(), "events.lid_close");
      }
    } else {
      kLog.info("lid opened");
      if (!config().events.lidOpen.empty()) {
        spawn(config().events.lidOpen.c_str(), "events.lid_open");
      }
    }
  }

  void Server::addTablet(wlr_input_device* device) {
    auto tablet = std::make_unique<TabletDevice>();
    tablet->server = this;
    tablet->device = device;
    tablet->v2 = wlr_tablet_create(m_tabletManager, m_seat->wlr(), device);
    tablet->destroy.notify = onTabletDestroy;
    wl_signal_add(&device->events.destroy, &tablet->destroy);
    m_cursor->attachInputDevice(device);
    applyTabletConfig(*tablet);
    m_tabletDevices.push_back(std::move(tablet));
    pairTabletPads();
    kLog.info("input: added tablet '{}'", deviceName(device));
  }

  void Server::applyTabletConfig(TabletDevice& tablet) {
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
    remapTablets();
  }

  void Server::applyTouchConfig(TouchDevice& touch) {
    if (wlr_input_device_is_libinput(touch.device) == 0) {
      kLog.debug("input: touch device '{}' is not a libinput device; touch settings skipped", deviceName(touch.device));
      return;
    }
    libinput_device* libinputDevice = wlr_libinput_get_device_handle(touch.device);
    if (libinputDevice == nullptr) {
      return;
    }
    const Config::Input::Touch& cfg = config().input.touch;
    if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
      libinput_device_config_send_events_set_mode(
          libinputDevice, cfg.enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
      );
    } else if (!cfg.enabled) {
      kLog.warn("input: '{}' cannot be disabled", deviceName(touch.device));
    }
  }

  void Server::addTabletPad(wlr_input_device* device) {
    auto pad = std::make_unique<TabletPadDevice>();
    pad->server = this;
    pad->device = device;
    pad->v2 = wlr_tablet_pad_create(m_tabletManager, m_seat->wlr(), device);
    wlr_tablet_pad* wlrPad = wlr_tablet_pad_from_input_device(device);
    pad->destroy.notify = onTabletPadDestroy;
    wl_signal_add(&device->events.destroy, &pad->destroy);
    pad->button.notify = onTabletPadButton;
    wl_signal_add(&wlrPad->events.button, &pad->button);
    pad->ring.notify = onTabletPadRing;
    wl_signal_add(&wlrPad->events.ring, &pad->ring);
    pad->strip.notify = onTabletPadStrip;
    wl_signal_add(&wlrPad->events.strip, &pad->strip);
    applyTabletPadConfig(*pad);
    m_tabletPads.push_back(std::move(pad));
    pairTabletPads();
    // Deliver an initial enter to the keyboard-focused surface so a client
    // already holding focus gets the pad without a focus change.
    if (wlr_surface* focused = m_seat->wlr()->keyboard_state.focused_surface;
        focused != nullptr && m_tabletPads.back()->tablet != nullptr) {
      TabletPadDevice* entry = m_tabletPads.back().get();
      entry->enteredSurface = focused;
      wlr_tablet_v2_tablet_pad_notify_enter(entry->v2, entry->tablet->v2, focused);
    }
    kLog.info("input: added tablet pad '{}'", deviceName(device));
  }

  void Server::applyTabletPadConfig(TabletPadDevice& pad) {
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

  void Server::pairTabletPads() {
    for (const auto& pad : m_tabletPads) {
      TabletDevice* match = nullptr;
      for (const auto& candidate : m_tabletDevices) {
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
      if (match == nullptr && m_tabletDevices.size() == 1) {
        match = m_tabletDevices.front().get();
      }
      if (pad->tablet != match && pad->enteredSurface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->enteredSurface);
        pad->enteredSurface = nullptr;
      }
      pad->tablet = match;
    }
  }

  void Server::remapTablets() {
    const Config::Input::Tablet& cfg = config().input.tablet;
    for (const auto& tablet : m_tabletDevices) {
      wlr_box region{};
      wlr_output* output = nullptr;
      if (cfg.mapToFocusedWindow) {
        if (View* view = View::fromSurface(m_seat->wlr()->keyboard_state.focused_surface)) {
          const wlr_box geo = view->geometryBox();
          if (geo.width > 0 && geo.height > 0) {
            region = {view->layoutTargetX(), view->layoutTargetY(), geo.width, geo.height};
          }
        }
      }
      if (wlr_box_empty(&region) && (cfg.mapToFocusedWindow || cfg.mapToFocusedOutput)) {
        if (Output* out = focusedOutput()) {
          output = out->wlr();
        }
      }
      if (wlr_box_empty(&region) && output == nullptr && !cfg.mapToOutput.empty()) {
        if (Output* out = outputFromName(cfg.mapToOutput)) {
          output = out->wlr();
        }
      }
      wlr_cursor_map_input_to_region(m_cursor->wlr(), tablet->device, &region);
      wlr_cursor_map_input_to_output(m_cursor->wlr(), tablet->device, output);
    }
  }

  void Server::remapTouches() {
    const Config::Input::Touch& cfg = config().input.touch;
    for (const auto& touch : m_touchDevices) {
      // wlroots leaves output_name unset for libinput devices; fall back to libinput's WL_OUTPUT udev property.
      const char* reported = wlr_touch_from_input_device(touch->device)->output_name;
      if (reported == nullptr && wlr_input_device_is_libinput(touch->device)) {
        reported = libinput_device_get_output_name(wlr_libinput_get_device_handle(touch->device));
      }
      Output* target =
          !cfg.mapToOutput.empty() ? outputFromName(cfg.mapToOutput) : defaultTouchOutput(outputs(), reported);
      wlr_cursor_map_input_to_output(m_cursor->wlr(), touch->device, target != nullptr ? target->wlr() : nullptr);
    }
  }

  wlr_tablet_v2_tablet* Server::tabletV2FromWlr(const wlr_tablet* tablet) const {
    if (tablet == nullptr) {
      return nullptr;
    }
    for (const auto& entry : m_tabletDevices) {
      if (&tablet->base == entry->device) {
        return entry->v2;
      }
    }
    return nullptr;
  }

  void Server::onTabletDestroy(wl_listener* listener, void* /*data*/) {
    TabletDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    for (const auto& pad : server->m_tabletPads) {
      if (pad->tablet != watch) {
        continue;
      }
      if (pad->enteredSurface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->enteredSurface);
        pad->enteredSurface = nullptr;
      }
      pad->tablet = nullptr;
    }
    std::erase_if(server->m_tabletDevices, [watch](const std::unique_ptr<TabletDevice>& entry) {
      return entry.get() == watch;
    });
    server->pairTabletPads();
  }

  void Server::onTabletPadButton(wl_listener* listener, void* data) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, button);
    auto* event = static_cast<wlr_tablet_pad_button_event*>(data);
    if (event->state == WLR_BUTTON_PRESSED) {
      watch->server->notifyInputActivity();
    } else {
      watch->server->notifyIdleActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_button(
        watch->v2, event->button, event->time_msec,
        event->state == WLR_BUTTON_PRESSED ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED
                                           : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED
    );
  }

  void Server::onTabletPadRing(wl_listener* listener, void* data) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, ring);
    auto* event = static_cast<wlr_tablet_pad_ring_event*>(data);
    if (event->position < 0) {
      watch->server->notifyIdleActivity();
    } else {
      watch->server->notifyInputActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_ring(
        watch->v2, event->ring, event->position, event->source == WLR_TABLET_PAD_RING_SOURCE_FINGER, event->time_msec
    );
  }

  void Server::onTabletPadStrip(wl_listener* listener, void* data) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, strip);
    auto* event = static_cast<wlr_tablet_pad_strip_event*>(data);
    if (event->position < 0) {
      watch->server->notifyIdleActivity();
    } else {
      watch->server->notifyInputActivity();
    }
    wlr_tablet_v2_tablet_pad_notify_strip(
        watch->v2, event->strip, event->position, event->source == WLR_TABLET_PAD_STRIP_SOURCE_FINGER, event->time_msec
    );
  }

  void Server::onPadKeyboardFocusChange(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_padKeyboardFocusChange);
    auto* event = static_cast<wlr_seat_keyboard_focus_change_event*>(data);
    for (const auto& pad : self->m_tabletPads) {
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

  void Server::onTabletPadDestroy(wl_listener* listener, void* /*data*/) {
    TabletPadDevice* watch;
    watch = wl_container_of(listener, watch, destroy);
    Server* server = watch->server;
    wl_list_remove(&watch->destroy.link);
    wl_list_remove(&watch->button.link);
    wl_list_remove(&watch->ring.link);
    wl_list_remove(&watch->strip.link);
    if (watch->enteredSurface != nullptr) {
      wlr_tablet_v2_tablet_pad_notify_leave(watch->v2, watch->enteredSurface);
    }
    std::erase_if(server->m_tabletPads, [watch](const std::unique_ptr<TabletPadDevice>& entry) {
      return entry.get() == watch;
    });
    server->pairTabletPads();
  }

  void Server::removeOutput(Output* output) {
    const bool hadRuntimeEffect = output->screenEffectSlot().runtimeSelector.has_value();
    m_overview->onOutputRemoved(output);
    m_gestures->cancelForOutput(output);
    if (!m_cursor->isPassthrough()) {
      m_cursor->resetMode();
    }
    m_effects.removeOutput(output);
    if (m_insertHint != nullptr && m_insertHint->output() == output) {
      m_insertHint->hideImmediate();
    }
    // wlroots 0.20 does not track output lifetime for layer surfaces, so their wlr_output pointer would dangle once the
    // output is freed. Destroy them now while the wlr_output is still valid.
    {
      wlr_output* dying = output->wlr();
      std::vector<wlr_layer_surface_v1*> toClose;
      for (const auto& ls : m_layerSurfaces) {
        if (ls->layerSurface() != nullptr && ls->layerSurface()->output == dying) {
          toClose.push_back(ls->layerSurface());
        }
      }
      for (wlr_layer_surface_v1* ls : toClose) {
        wlr_layer_surface_v1_destroy(ls);
      }
    }
    // Dropping the snapshot unregisters it and destroys its scene tree.
    std::erase_if(m_closeSnapshots, [this, output](const std::unique_ptr<CloseSnapshot>& snap) {
      if (!snap->animatesOn(output)) {
        return false;
      }
      unregisterAnimatable(snap.get());
      return true;
    });

    Output* fallback = nullptr;
    for (const auto& entry : m_outputs) {
      // Prefer a live monitor: rehoming windows onto a disabled one would
      // strand them off-screen.
      if (entry.get() != output && entry->wlr()->enabled) {
        fallback = entry.get();
        break;
      }
    }

    reassignOutputViews(output, fallback);
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->releaseOutput(output);
    }

    if (m_sessionLock != nullptr) {
      m_sessionLock->forgetOutput(output->wlr());
    }
    std::erase_if(m_outputs, [output](const std::unique_ptr<Output>& entry) { return entry.get() == output; });
    if (hadRuntimeEffect && !m_stopping) {
      m_effects.prepare(m_renderer);
    }
    markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
    if (m_sessionLocked) {
      updateLockBlank();
    }
    if (m_sessionLock != nullptr) {
      m_sessionLock->outputsChanged();
    }
    updateOutputManagerConfig();
    // Scratchpad and pinned views rehome without going through setWorkspace.
    refreshSurfaceScales();
  }

  void Server::reassignOutputViews(Output* source, Output* destination) {
    if (source == nullptr || source == destination) {
      return;
    }
    WorkspaceGroup* sourceGroup = source->workspaceGroup();
    Workspace* targetWorkspace = destination != nullptr && destination->workspaceGroup() != nullptr
        ? destination->workspaceGroup()->active()
        : nullptr;
    if (sourceGroup != nullptr) {
      sourceGroup->invalidateLaunchReservations();
    }
    const char* sourceName = source->wlr()->name;
    const auto ambiguousIdentity = [this](const Output* output) {
      const OutputIdentity identity = output->identity();
      return std::ranges::any_of(m_outputs, [output, identity](const auto& candidate) {
        return candidate.get() != output
            && candidate->wlr()->enabled
            && outputIdentityMatches(identity, candidate->identity());
      });
    };
    if (sourceGroup != nullptr
        && sourceGroup->active() != nullptr
        && !sourceGroup->active()->displacedWorkspace()
        && sourceName != nullptr) {
      const OutputIdentity sourceIdentity = source->identity();
      const bool reconnectByConnector = ambiguousIdentity(source);
      OutputIdentity reconnectIdentity = sourceIdentity;
      if (reconnectByConnector) {
        reconnectIdentity.serial = {};
      }
      const auto existing =
          std::ranges::find_if(m_displacedWorkspaceSelections, [reconnectIdentity](const auto& selection) {
            return outputIdentityMatches(selection.reconnectIdentity(), reconnectIdentity);
          });
      if (existing == m_displacedWorkspaceSelections.end()) {
        m_displacedWorkspaceSelections.push_back({
            .outputName = sourceName,
            .outputMake = std::string(sourceIdentity.make),
            .outputModel = std::string(sourceIdentity.model),
            .outputSerial = std::string(sourceIdentity.serial),
            .reconnectByConnector = reconnectByConnector,
            .workspaceName = sourceGroup->active()->name(),
            .workspaceIndex = sourceGroup->active()->index(),
            .workspaceNamed = sourceGroup->active()->named(),
            .configGeneration = configStore().generation(),
        });
      }
    }
    const auto rememberWorkspace = [this, &ambiguousIdentity](Workspace* workspace, Output* output, bool tiledOnly) {
      std::shared_ptr<const DisplacedWorkspace> origin = workspace->displacedWorkspace();
      if (!origin) {
        const OutputIdentity identity = output->identity();
        origin = std::make_shared<const DisplacedWorkspace>(DisplacedWorkspace{
            .outputName = std::string(identity.connector),
            .outputMake = std::string(identity.make),
            .outputModel = std::string(identity.model),
            .outputSerial = std::string(identity.serial),
            .reconnectByConnector = ambiguousIdentity(output),
            .workspaceName = workspace->name(),
            .workspaceIndex = workspace->index(),
            .workspaceNamed = workspace->named(),
            .configGeneration = configStore().generation(),
            .layoutModeOverride = workspace->layoutModeOverride(),
            .transferredLayout =
                workspace->transferred() ? std::make_optional(workspace->layoutConfig()) : std::nullopt,
        });
      }
      const wlr_box outputBox = output->layoutBox();
      const LayoutCapture capture = workspace->scrollingLayout() != nullptr
          ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
          : workspace->layout().captureState();
      for (const auto& view : m_registry.placementRoots()) {
        if (view->workspace() != workspace || view->displacedHome()) {
          continue;
        }
        const auto member = std::ranges::find_if(capture.members, [view = view.get()](const LayoutMember& entry) {
          return entry.view == view;
        });
        if (tiledOnly && member == capture.members.end()) {
          continue;
        }
        if (view->floating()) {
          view->rememberFloatingPosition();
        }
        View::DisplacedHome home{
            .outputName = origin->outputName,
            .workspaceName = origin->workspaceName,
            .workspaceIndex = origin->workspaceIndex,
            .workspaceNamed = origin->workspaceNamed,
            .layoutSnapshot = nullptr,
            .layoutMember = 0,
            .ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent,
            .pendingNamedScrollingColumnExtentPx = std::nullopt,
            .pendingNamedScrollingColumnExtent = std::nullopt,
            .layoutModeOverride = workspace->layoutModeOverride(),
            .floatingOutputPosition = std::nullopt,
            .configGeneration = configStore().generation(),
            .layoutProtectionOnly = tiledOnly,
            .workspaceOrigin = origin,
        };
        if (view->floating() && outputBox.width > 0 && outputBox.height > 0) {
          home.floatingOutputPosition = {{
              static_cast<double>(view->layoutTargetX() - outputBox.x) / outputBox.width,
              static_cast<double>(view->layoutTargetY() - outputBox.y) / outputBox.height,
          }};
        }
        if (member != capture.members.end()) {
          home.layoutSnapshot = capture.snapshot;
          home.layoutMember = member->id;
        }
        view->markDisplaced(std::move(home));
      }
      return origin;
    };

    if (sourceGroup != nullptr) {
      std::vector<View*> leaving;
      for (const auto& view : m_registry.placementRoots()) {
        Workspace* workspace = view->workspace();
        if (workspace == nullptr || workspace->group() != sourceGroup) {
          continue;
        }
        leaving.push_back(view.get());
      }

      struct EvacuatedWorkspace {
        std::shared_ptr<WorkspaceLaunchAnchor> source;
        std::shared_ptr<const DisplacedWorkspace> origin;
        ResolvedLayoutConfig layout;
        std::optional<LayoutMode> layoutOverride;
        LayoutCapture capture;
        std::vector<View*> views;
        View* focused = nullptr;
      };
      std::vector<EvacuatedWorkspace> workspaces;
      // Capture every source before moving a view. Reservation anchors keep
      // dynamic reconciliation from deleting the batches still being moved.
      for (size_t index = 0; index < sourceGroup->workspaceCount(); ++index) {
        Workspace* workspace = sourceGroup->workspaceAt(index);
        refreshDisplacedWorkspace(*workspace);
        EvacuatedWorkspace batch{
            .source = workspace->reserveForLaunch(),
            .origin = rememberWorkspace(workspace, source, false),
            .layout = workspace->layoutConfig(),
            .layoutOverride = workspace->layoutModeOverride(),
            .capture = workspace->scrollingLayout() != nullptr
                ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
                : workspace->layout().captureState(),
            .views = {},
            .focused = workspace->focusedView(),
        };
        for (View* view : leaving) {
          if (view->workspace() == workspace) {
            batch.views.push_back(view);
          }
        }
        if (!batch.views.empty()) {
          workspaces.push_back(std::move(batch));
        }
      }

      bool protectedFallback = false;
      for (const EvacuatedWorkspace& batch : workspaces) {
        const bool hasOrdinaryViews =
            std::ranges::any_of(batch.views, [](const View* view) { return !view->pinned(); });
        Workspace* refuge =
            hasOrdinaryViews ? displacedWorkspaceDestination(batch.origin, destination, source) : targetWorkspace;
        const bool separate = refuge != nullptr && refuge->displacedWorkspace() != nullptr;
        const auto hold = refuge != nullptr ? refuge->reserveForLaunch() : nullptr;
        bool capturedLayout = false;
        if (separate) {
          refuge->applyLayoutConfig(batch.layout);
          if (batch.layoutOverride) {
            refuge->overrideLayoutMode(*batch.layoutOverride);
          }
          capturedLayout = batch.capture.snapshot != nullptr
              && refuge->layout().restoreState(*batch.capture.snapshot, batch.capture.members);
        } else if (refuge != nullptr && !protectedFallback) {
          // Only exhausted inventories need to mix with a native workspace.
          // Keep its clean layout available for the existing restore path.
          rememberWorkspace(refuge, refuge->group()->output(), true);
          protectedFallback = true;
        }
        for (View* view : batch.views) {
          if (view->displacedHome() && view->displacedHome()->layoutProtectionOnly) {
            View::DisplacedHome home = *view->displacedHome();
            home.layoutProtectionOnly = false;
            view->markDisplaced(std::move(home));
          }
          const bool floating = view->floating();
          Workspace* target = view->pinned() ? targetWorkspace : refuge;
          view->setWorkspace(target, !capturedLayout || target != refuge);
          if (floating && target != nullptr) {
            view->restoreFloatingPosition(false);
          }
        }
        if (separate) {
          refuge->setFocusedView(batch.focused);
          if (capturedLayout && refuge->scrollingLayout() != nullptr) {
            refuge->scrollingLayout()->restoreSnapshotViewport(
                *batch.capture.snapshot, refuge->scrollViewportExtent(), false
            );
          }
          refuge->markArrange(false);
        }
      }
    }
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->moveOutput(source, destination);
    }
    if (sourceGroup != nullptr) {
      // A disabled output draws no frame to finish its now-empty layouts.
      sourceGroup->reconcileDynamic();
      sourceGroup->flushArrange();
    }
  }

  void Server::refreshDisplacedWorkspace(Workspace& workspace) {
    const auto& origin = workspace.displacedWorkspace();
    if (!origin) {
      return;
    }
    const auto belongsToOrigin = [&origin](const View::DisplacedHome& home) {
      return home.outputName == origin->outputName
          && home.workspaceName == origin->workspaceName
          && home.workspaceIndex == origin->workspaceIndex
          && home.workspaceNamed == origin->workspaceNamed;
    };
    // An unmapped peer still needs its slot in the original complete snapshot.
    // Otherwise the live temporary layout is authoritative, including edits
    // and new members made while the original output was absent.
    if (std::ranges::any_of(m_registry.all(), [&belongsToOrigin](const auto& view) {
          return !view->mapped()
              && view->displacedHome()
              && view->displacedHome()->layoutSnapshot
              && belongsToOrigin(*view->displacedHome());
        })) {
      return;
    }
    const LayoutCapture capture = workspace.scrollingLayout() != nullptr
        ? workspace.scrollingLayout()->captureStateForViewport(workspace.scrollViewportExtent())
        : workspace.layout().captureState();
    for (const LayoutMember& member : capture.members) {
      View* view = member.view;
      if (view == nullptr || !view->mapped() || !view->displacedHome() || !belongsToOrigin(*view->displacedHome())) {
        continue;
      }
      View::DisplacedHome home = *view->displacedHome();
      home.layoutSnapshot = capture.snapshot;
      home.layoutMember = member.id;
      home.layoutModeOverride = workspace.layoutModeOverride();
      home.configGeneration = configStore().generation();
      home.ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent;
      view->markDisplaced(std::move(home));
    }
  }

  Workspace* Server::displacedWorkspaceDestination(
      const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, Output* excluded
  ) {
    const auto onOutput = [&](Output* output) -> Workspace* {
      if (output == nullptr
          || output == excluded
          || !output->desktopEnabled()
          || !output->wlr()->enabled
          || output->workspaceGroup() == nullptr) {
        return nullptr;
      }
      return output->workspaceGroup()->displacedDestination(home);
    };
    if (Workspace* workspace = onOutput(preferred)) {
      return workspace;
    }
    for (const auto& output : m_outputs) {
      if (output.get() != preferred) {
        if (Workspace* workspace = onOutput(output.get())) {
          return workspace;
        }
      }
    }
    if (preferred != nullptr
        && preferred != excluded
        && preferred->wlr()->enabled
        && preferred->workspaceGroup() != nullptr) {
      kLog.warn(
          "all enabled outputs reached the workspace limit; merging displaced workspace {} from {}",
          home->workspaceName, home->outputName
      );
      WorkspaceGroup* group = preferred->workspaceGroup();
      if (!group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (!group->workspaceAt(index)->displacedWorkspace()) {
          return group->workspaceAt(index);
        }
      }
    }
    return nullptr;
  }

  // Deferred to idle: outputs come back one at a time, and a returning one has no workspace group until addOutput is
  // done with it.
  void Server::scheduleDisplacedViewRestore() {
    if (m_displacedRestoreIdle != nullptr) {
      return;
    }
    m_displacedRestoreIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_display), onDisplacedRestoreIdle, this);
    if (m_displacedRestoreIdle == nullptr) {
      kLog.error("failed to register displaced window restore idle source");
    }
  }

  void Server::onDisplacedRestoreIdle(void* data) {
    auto* server = static_cast<Server*>(data);
    server->m_displacedRestoreIdle = nullptr;
    server->restoreDisplacedViews();
  }

  void Server::restoreDisplacedViews() {
    Output* fallback = outputFromWlr(preferredOutput());
    if (fallback == nullptr) {
      return;
    }
    const auto nativeFallback = [](WorkspaceGroup* group) -> Workspace* {
      if (group->active() != nullptr && !group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        Workspace* workspace = group->workspaceAt(index);
        if (!workspace->displacedWorkspace()) {
          return workspace;
        }
      }
      return nullptr;
    };
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          refreshDisplacedWorkspace(*group->workspaceAt(index));
        }
      }
    }
    std::vector<View*> displaced;
    for (const auto& entry : m_registry.all()) {
      if (entry->displacedHome()) {
        displaced.push_back(entry.get());
      }
    }
    const auto homeIsAvailable = [this](const View* view) {
      const View::DisplacedHome& home = *view->displacedHome();
      Output* output = home.workspaceOrigin ? outputFromIdentity(home.workspaceOrigin->reconnectIdentity())
                                            : outputFromName(home.outputName);
      return output != nullptr && output->workspaceGroup() != nullptr;
    };
    // Available homes go first, before refugees can occupy their layouts.
    // Within an output, resolving and populating numbered workspaces in order
    // lets a dynamic group create workspace N+1 before it is requested.
    std::ranges::sort(displaced, [homeIsAvailable](const View* lhs, const View* rhs) {
      const View::DisplacedHome& left = *lhs->displacedHome();
      const View::DisplacedHome& right = *rhs->displacedHome();
      const bool leftAvailable = homeIsAvailable(lhs);
      const bool rightAvailable = homeIsAvailable(rhs);
      if (leftAvailable != rightAvailable) {
        return leftAvailable;
      }
      if (leftAvailable && left.layoutProtectionOnly != right.layoutProtectionOnly) {
        return !left.layoutProtectionOnly;
      }
      if (left.outputName != right.outputName) {
        return left.outputName < right.outputName;
      }
      return left.workspaceIndex != right.workspaceIndex ? left.workspaceIndex < right.workspaceIndex
                                                         : left.workspaceName < right.workspaceName;
    });

    struct RestoredViewport {
      std::shared_ptr<const LayoutSnapshot> snapshot;
      Workspace* workspace = nullptr;
      bool geometryUnchanged = false;
    };
    std::vector<RestoredViewport> restoredViewports;
    size_t restored = 0;

    for (size_t first = 0; first < displaced.size();) {
      const View::DisplacedHome groupHome = *displaced[first]->displacedHome();
      size_t last = first + 1;
      while (last < displaced.size()) {
        const View::DisplacedHome& candidate = *displaced[last]->displacedHome();
        if (candidate.outputName != groupHome.outputName
            || candidate.workspaceName != groupHome.workspaceName
            || candidate.workspaceIndex != groupHome.workspaceIndex
            || candidate.workspaceNamed != groupHome.workspaceNamed
            || candidate.layoutProtectionOnly != groupHome.layoutProtectionOnly) {
          break;
        }
        ++last;
      }

      Output* target = groupHome.workspaceOrigin ? outputFromIdentity(groupHome.workspaceOrigin->reconnectIdentity())
                                                 : outputFromName(groupHome.outputName);
      WorkspaceGroup* targetGroup = target != nullptr ? target->workspaceGroup() : nullptr;
      const bool homeAvailable = targetGroup != nullptr;
      Workspace* workspace = nullptr;
      std::shared_ptr<WorkspaceLaunchAnchor> refugeHold;
      if (!homeAvailable) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          if (view->pinned() && view->workspace() == nullptr) {
            view->setWorkspace(fallback->workspaceGroup()->active());
            view->restoreFloatingPosition(false);
            ++restored;
          }
        }
        const bool needsRefuge = std::ranges::any_of(
            displaced.begin() + static_cast<std::ptrdiff_t>(first),
            displaced.begin() + static_cast<std::ptrdiff_t>(last),
            [](const View* view) { return !view->pinned() && view->workspace() == nullptr; }
        );
        if (!needsRefuge) {
          first = last;
          continue;
        }
        workspace = groupHome.workspaceOrigin ? displacedWorkspaceDestination(groupHome.workspaceOrigin, fallback)
                                              : fallback->workspaceGroup()->active();
        if (workspace == nullptr || !workspace->displacedWorkspace()) {
          if (workspace != nullptr) {
            for (size_t index = first; index < last; ++index) {
              View* view = displaced[index];
              if (view->workspace() == nullptr) {
                const bool floating = view->floating();
                view->setWorkspace(workspace);
                if (floating) {
                  view->restoreFloatingPosition(false);
                }
                ++restored;
              }
            }
          }
          first = last;
          continue;
        }
        refugeHold = workspace->reserveForLaunch();
        targetGroup = workspace->group();
        target = targetGroup->output();
      } else if (groupHome.workspaceOrigin && groupHome.workspaceOrigin->transferredLayout) {
        workspace = targetGroup->restoreTransferredWorkspace(*groupHome.workspaceOrigin);
      } else if (groupHome.workspaceNamed) {
        workspace = targetGroup->workspaceNamed(groupHome.workspaceName);
        if ((workspace == nullptr || workspace->displacedWorkspace())
            && groupHome.workspaceOrigin
            && groupHome.workspaceOrigin->configGeneration == configStore().generation()
            && !outputNamesEqual(groupHome.outputName, target->identity().connector)) {
          workspace = targetGroup->restoreTransferredWorkspace(*groupHome.workspaceOrigin);
        }
      } else {
        if (targetGroup->dynamic()) {
          // A recreated dynamic group starts with its configured names and
          // sentinel. Materialize the saved anonymous position before
          // restoring its surviving windows.
          while (targetGroup->workspaceCount() <= groupHome.workspaceIndex) {
            if (targetGroup->insertDynamicWorkspace(targetGroup->workspaceCount()) == nullptr) {
              break;
            }
          }
        }
        workspace = targetGroup->workspaceAt(groupHome.workspaceIndex);
        if (targetGroup->dynamic() && workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          workspace = targetGroup->insertDynamicWorkspace(groupHome.workspaceIndex);
        }
      }
      if (workspace != nullptr && workspace->displacedWorkspace() && homeAvailable) {
        workspace = nullptr;
      }
      const bool selectorMatched = workspace != nullptr;
      if (workspace == nullptr) {
        workspace = nativeFallback(targetGroup);
      }
      if (workspace == nullptr) {
        first = last;
        continue;
      }
      const auto applyPendingNamedScrollingColumnExtent = [workspace](View* view, const View::DisplacedHome& home) {
        if ((!home.pendingNamedScrollingColumnExtentPx && !home.pendingNamedScrollingColumnExtent)
            || !view->namedScrollingColumnName()) {
          return;
        }
        ScrollingLayout* scrolling = workspace->scrollingLayout();
        const int column = scrolling != nullptr ? scrolling->columnOf(view) : -1;
        if (column >= 0) {
          if (home.pendingNamedScrollingColumnExtentPx) {
            scrolling->setWidthFromPixels(
                column, workspace->scrollViewportExtent(), *home.pendingNamedScrollingColumnExtentPx
            );
          } else if (home.pendingNamedScrollingColumnExtent) {
            scrolling->setWidthFraction(column, *home.pendingNamedScrollingColumnExtent);
          }
          workspace->markArrange(false);
        }
      };

      struct SnapshotCandidate {
        std::shared_ptr<const LayoutSnapshot> snapshot;
        std::vector<View*> views;
        View::DisplacedHome representative;
      };
      std::vector<SnapshotCandidate> candidates;
      if (selectorMatched) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          const View::DisplacedHome& home = *view->displacedHome();
          if (!view->tiled() || home.layoutSnapshot == nullptr) {
            continue;
          }
          auto candidate = std::ranges::find_if(candidates, [&home](const SnapshotCandidate& entry) {
            return entry.snapshot.get() == home.layoutSnapshot.get();
          });
          if (candidate == candidates.end()) {
            candidates.push_back({
                .snapshot = home.layoutSnapshot,
                .views = {},
                .representative = home,
            });
            candidate = std::prev(candidates.end());
          }
          candidate->views.push_back(view);
        }
      }

      SnapshotCandidate* exact = nullptr;
      for (SnapshotCandidate& candidate : candidates) {
        if (exact == nullptr
            || candidate.views.size() > exact->views.size()
            || (candidate.views.size() == exact->views.size()
                && candidate.snapshot->memberCount() > exact->snapshot->memberCount())) {
          exact = &candidate;
        }
      }
      if (exact != nullptr
          && workspace->layoutMode() != exact->snapshot->mode()
          && exact->representative.layoutModeOverride.has_value()
          && *exact->representative.layoutModeOverride == exact->snapshot->mode()
          && exact->representative.configGeneration == configStore().generation()) {
        workspace->overrideLayoutMode(*exact->representative.layoutModeOverride);
      }
      if (exact != nullptr && workspace->layoutMode() != exact->snapshot->mode()) {
        exact = nullptr;
      }
      const bool snapshotMemberIsUnmapped = exact != nullptr
          && std::ranges::any_of(displaced.begin() + static_cast<std::ptrdiff_t>(first),
                                 displaced.begin() + static_cast<std::ptrdiff_t>(last), [exact](const View* view) {
                                   const auto& home = view->displacedHome();
                                   return !view->mapped()
                                       && home.has_value()
                                       && home->layoutSnapshot.get() == exact->snapshot.get();
                                 });

      std::vector<View*> exactViews;
      if (exact != nullptr) {
        for (View* view : exact->views) {
          const bool ownsNamedScrollingColumnExtent = view->displacedHome()->ownsNamedScrollingColumnExtent;
          view->setWorkspace(workspace, false);
          view->m_ownsNamedScrollingColumnExtent = ownsNamedScrollingColumnExtent;
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            exactViews.push_back(view);
          }
        }
      }

      if (exact != nullptr && !exactViews.empty()) {
        std::vector<View*> previousOrder;
        for (const Column& column : workspace->layout().columns()) {
          for (View* view : column.views) {
            if (view != nullptr && std::ranges::find(previousOrder, view) == previousOrder.end()) {
              previousOrder.push_back(view);
            }
          }
        }
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && workspace->layout().columnOf(view) >= 0) {
            workspace->layoutDetach(view, false);
          }
        }

        std::vector<LayoutMember> members;
        members.reserve(exactViews.size());
        for (View* view : exactViews) {
          const View::DisplacedHome& home = *view->displacedHome();
          members.push_back({.id = home.layoutMember, .view = view});
        }
        const bool restoredState = workspace->layout().restoreState(*exact->snapshot, members);
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            workspace->layoutAttach(view);
          }
        }
        if (!restoredState) {
          for (View* view : exactViews) {
            if (view->workspace() == workspace && view->mapped() && view->tiled()) {
              workspace->layoutAttach(view);
            }
          }
        } else {
          if (workspace->scrollingLayout() != nullptr) {
            restoredViewports.push_back({
                .snapshot = exact->snapshot,
                .workspace = workspace,
                .geometryUnchanged = exact->representative.configGeneration == configStore().generation(),
            });
          }
          workspace->markArrange(false);
        }
        for (View* view : exactViews) {
          applyPendingNamedScrollingColumnExtent(view, *view->displacedHome());
        }
        restored += exactViews.size();
      }

      const bool foreignRefugeesRemain =
          std::ranges::any_of(m_registry.all(), [&groupHome, workspace](const auto& entry) {
            const auto& home = entry->displacedHome();
            return entry->workspace() == workspace && home.has_value() && home->outputName != groupHome.outputName;
          });
      const bool retainLayoutProtection =
          exact != nullptr && exact->representative.layoutProtectionOnly && foreignRefugeesRemain;
      const auto retainHome = [exact, retainLayoutProtection, snapshotMemberIsUnmapped, selectorMatched, workspace,
                               homeAvailable](const View* view) {
        const auto& home = view->displacedHome();
        if (!home) {
          return false;
        }
        return !homeAvailable
            || (retainLayoutProtection && home->layoutProtectionOnly)
            || (snapshotMemberIsUnmapped && home->layoutSnapshot.get() == exact->snapshot.get())
            || (!view->mapped()
                && selectorMatched
                && home->layoutSnapshot != nullptr
                && workspace->layoutMode() == home->layoutSnapshot->mode());
      };

      for (size_t index = first; index < last; ++index) {
        View* view = displaced[index];
        if (!homeAvailable && view->pinned()) {
          continue;
        }
        if (std::ranges::find(exactViews, view) != exactViews.end()) {
          if (!retainHome(view)) {
            view->clearDisplaced();
          }
          continue;
        }
        const View::DisplacedHome home = *view->displacedHome();
        const bool floating = view->floating();
        if (!retainHome(view)) {
          view->clearDisplaced();
        }
        const bool moved = view->workspace() != workspace;
        if (moved) {
          view->setWorkspace(workspace);
        }
        applyPendingNamedScrollingColumnExtent(view, home);
        if (floating && home.floatingOutputPosition && target != nullptr) {
          const wlr_box outputBox = target->layoutBox();
          if (outputBox.width > 0 && outputBox.height > 0) {
            view->cancelPositionAnimation();
            // The fractions are proportional to the output box; on a smaller output the result can resolve outside
            // the grabbable margin, so the placement is clamped like any other restore.
            const FloatingPoint restored{
                .x = outputBox.x + static_cast<int>(std::lround((*home.floatingOutputPosition)[0] * outputBox.width)),
                .y = outputBox.y + static_cast<int>(std::lround((*home.floatingOutputPosition)[1] * outputBox.height)),
            };
            const FloatingPoint origin = view->grabbableOrigin(restored, view->floatingUsableArea());
            view->setPosition(origin.x, origin.y);
          }
        } else if (floating && moved) {
          view->restoreFloatingPosition(true);
        }
        restored += moved ? 1 : 0;
      }

      first = last;
    }

    if (m_scratchpadManager != nullptr) {
      restored += m_scratchpadManager->restoreDisplaced(fallback);
    }

    // A fixed-size client can finish mapping while every output is absent. It never had a workspace, so it has no
    // displaced home for the restore pass above to find. Scratchpad entries are intentionally workspace-less; attach
    // every other mapped orphan once an output can own it.
    WorkspaceGroup* fallbackGroup = fallback->workspaceGroup();
    Workspace* refuge = fallbackGroup != nullptr ? fallbackGroup->active() : nullptr;
    if (refuge != nullptr) {
      for (const auto& entry : m_registry.placementRoots()) {
        View* view = entry.get();
        if (!view->mapped()
            || view->workspace() != nullptr
            || (m_scratchpadManager != nullptr && m_scratchpadManager->contains(view))) {
          continue;
        }
        const bool floating = view->floating();
        const bool positioned = view->m_positioned;
        const ResolvedWindowRule rule = view->resolvedRules();
        if (!view->attachToAvailableWorkspace(rule, LayoutAttachOrigin::ExistingView)) {
          continue;
        }
        if (floating) {
          if (positioned) {
            view->restoreFloatingPosition(false);
          } else {
            view->placeInUsableArea(rule.defaultPosition);
          }
          if (Workspace* workspace = view->workspace()) {
            workspace->syncViewPresentation(view);
          }
        }
        ++restored;
      }
    }

    bool workspaceSelectionRestored = false;
    for (auto selection = m_displacedWorkspaceSelections.begin(); selection != m_displacedWorkspaceSelections.end();) {
      Output* output = outputFromIdentity(selection->reconnectIdentity());
      WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
      if (group == nullptr) {
        ++selection;
        continue;
      }

      Workspace* workspace = selection->workspaceNamed ? group->workspaceNamed(selection->workspaceName) : nullptr;
      if (selection->workspaceNamed
          && (workspace == nullptr || workspace->displacedWorkspace())
          && selection->configGeneration == configStore().generation()
          && !outputNamesEqual(selection->outputName, output->identity().connector)) {
        DisplacedWorkspace origin{
            .outputName = selection->outputName,
            .outputMake = selection->outputMake,
            .outputModel = selection->outputModel,
            .outputSerial = selection->outputSerial,
            .workspaceName = selection->workspaceName,
            .workspaceIndex = selection->workspaceIndex,
            .workspaceNamed = true,
            .configGeneration = selection->configGeneration,
            .layoutModeOverride = std::nullopt,
            .transferredLayout = std::nullopt,
        };
        workspace = group->restoreTransferredWorkspace(origin);
      }
      if (!selection->workspaceNamed && group->dynamic()) {
        while (group->workspaceCount() <= selection->workspaceIndex) {
          if (group->insertDynamicWorkspace(group->workspaceCount()) == nullptr) {
            break;
          }
        }
        workspace = group->workspaceAt(selection->workspaceIndex);
        if (workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          Workspace* inserted = group->insertDynamicWorkspace(selection->workspaceIndex);
          workspace = inserted != nullptr ? inserted : group->active();
        }
      }
      if (workspace == nullptr && group->workspaceCount() > 0) {
        workspace = group->workspaceAt(std::min(selection->workspaceIndex, group->workspaceCount() - 1));
      }
      if (workspace != nullptr && workspace->displacedWorkspace()) {
        workspace = nativeFallback(group);
      }
      if (workspace == nullptr) {
        ++selection;
        continue;
      }
      group->activate(workspace, false);
      selection = m_displacedWorkspaceSelections.erase(selection);
      workspaceSelectionRestored = true;
    }

    if (restored > 0) {
      kLog.info("restored {} displaced windows", restored);
      refreshSurfaceScales();
    }
    if (restored > 0 || workspaceSelectionRestored) {
      refocus();
    }

    // Refocus can reveal another scrolling lane. Reapply the snapshot anchor
    // synchronously while both the snapshot and its surviving views are alive.
    for (const RestoredViewport& restoredViewport : restoredViewports) {
      Workspace* workspace = restoredViewport.workspace;
      if (workspace == nullptr || workspace->layoutMode() != restoredViewport.snapshot->mode()) {
        continue;
      }
      if (ScrollingLayout* scrolling = workspace->scrollingLayout(); scrolling != nullptr) {
        scrolling->restoreSnapshotViewport(
            *restoredViewport.snapshot, workspace->scrollViewportExtent(), restoredViewport.geometryUnchanged
        );
      }
      workspace->markArrange(false);
    }
    if (restored > 0 || workspaceSelectionRestored) {
      scheduleIpcWindowsEvent();
    }
  }

  bool Server::setKeyboardLayout(std::string_view layout) {
    if (layout.empty()) {
      return false;
    }
    Keyboard* source = nullptr;
    if (m_keyboardLayoutSource != nullptr && m_keyboardLayoutSource->setLayoutByName(layout)) {
      source = m_keyboardLayoutSource;
    } else {
      for (const auto& keyboard : m_keyboards) {
        if (keyboard.get() != m_keyboardLayoutSource && keyboard->setLayoutByName(layout)) {
          source = keyboard.get();
          break;
        }
      }
    }
    if (source == nullptr) {
      return false;
    }
    m_keyboardLayoutSource = source;
    syncKeyboardLayout(source);
    notifyKeyboardLayoutIpc();
    return true;
  }

  void Server::notifyKeyboardEnter(wlr_surface* surface, KeyboardGrab grab) {
    if (m_inputCapture != nullptr && (m_inputCapture->capabilities() & 1U) != 0) {
      return;
    }
    wlr_seat* seat = m_seat->wlr();
    wlr_surface* previous = seat->keyboard_state.focused_surface;
    const bool leavesXwayland = m_xwayland != nullptr
        && previous != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(previous) != nullptr
        && surface != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(surface) == nullptr;

    if (config().input.keyboard.trackLayout == TrackLayout::Window) {
      if (const auto state = keyboardLayoutState();
          state.has_value() && state->currentIndex < state->names.size() && !state->names.empty()) {
        const std::string_view current = state->names[state->currentIndex];
        if (!current.empty()) {
          m_surfaceLayouts.remember(seat->keyboard_state.focused_surface, current);
          if (surface != nullptr) {
            const std::optional<std::string_view> recalled = m_surfaceLayouts.recall(surface);
            const std::string_view target = recalled.value_or(state->names.front());
            if (!target.empty() && target != current) {
              // Drop focus before changing the group so the outgoing client
              // cannot receive the incoming surface's modifier state.
              wlr_seat_keyboard_notify_clear_focus(seat);
              if (!setKeyboardLayout(target) && recalled.has_value()) {
                m_surfaceLayouts.forget(surface);
                setKeyboardLayout(state->names.front());
              }
            }
          }
        }
      }
    }

    // An active grab's enter handler decides where focus goes; an xdg_popup grab ignores it entirely.
    const auto enter =
        [seat,
         grab](wlr_surface* target, const uint32_t* keycodes, size_t count, const wlr_keyboard_modifiers* modifiers) {
          if (grab == KeyboardGrab::Bypass) {
            wlr_seat_keyboard_enter(seat, target, keycodes, count, modifiers);
          } else {
            wlr_seat_keyboard_notify_enter(seat, target, keycodes, count, modifiers);
          }
        };

    wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat);
    if (keyboard == nullptr) {
      enter(surface, nullptr, 0, nullptr);
      if (leavesXwayland) {
        m_xwayland->scheduleFocusClear();
      }
      return;
    }

    // The device's key array is physical state. Keys a bind consumed never
    // reached a client and their release never will, so handing them over as
    // held keys strands them: XWayland turns that into an endless key repeat.
    const std::unordered_set<uint32_t>* consumed = nullptr;
    for (const std::unique_ptr<Keyboard>& entry : m_keyboards) {
      if (entry->wlr() == keyboard) {
        consumed = &entry->consumedKeycodes();
        break;
      }
    }
    if (consumed == nullptr || consumed->empty()) {
      enter(surface, keyboard->keycodes, keyboard->num_keycodes, &keyboard->modifiers);
      if (leavesXwayland) {
        m_xwayland->scheduleFocusClear();
      }
      return;
    }
    std::array<uint32_t, WLR_KEYBOARD_KEYS_CAP> forwarded{};
    size_t count = 0;
    for (size_t i = 0; i < keyboard->num_keycodes; ++i) {
      if (!consumed->contains(keyboard->keycodes[i])) {
        forwarded[count++] = keyboard->keycodes[i];
      }
    }
    enter(surface, forwarded.data(), count, &keyboard->modifiers);
    if (leavesXwayland) {
      m_xwayland->scheduleFocusClear();
    }
  }

  void Server::forgetConsumedKeycodes() {
    for (const std::unique_ptr<Keyboard>& entry : m_keyboards) {
      entry->forgetConsumedKeycodes();
    }
  }

  void Server::notifyKeyboardClearFocus() {
    wlr_seat* seat = m_seat->wlr();
    // Remember what the outgoing surface was using, but leave the active layout
    // alone because no incoming surface has a layout to restore.
    if (config().input.keyboard.trackLayout == TrackLayout::Window) {
      if (const auto state = keyboardLayoutState(); state.has_value() && state->currentIndex < state->names.size()) {
        m_surfaceLayouts.remember(seat->keyboard_state.focused_surface, state->names[state->currentIndex]);
      }
    }
    wlr_seat_keyboard_notify_clear_focus(seat);
  }

  void Server::rememberKeyboardInputSource(Keyboard& keyboard) {
    if (m_inputMethodRelay == nullptr || !m_inputMethodRelay->ownsKeyboard(keyboard.wlr())) {
      m_keyboardInputSource = &keyboard;
    }
    if (!m_stopping && m_keyboardLeds != nullptr) {
      m_keyboardLeds->update(keyboard.wlr());
    }
  }

  bool Server::syncingKeyboardLocks() const { return m_keyboardLeds != nullptr && m_keyboardLeds->syncing(); }

  void Server::refreshKeyboardLeds() {
    if (!m_stopping && m_keyboardLeds != nullptr) {
      m_keyboardLeds->update();
    }
  }

  void Server::removeKeyboard(Keyboard* keyboard) {
    if (m_inputCapture != nullptr) {
      m_inputCapture->removeKeyboard(keyboard->wlr());
    }
    wlr_seat* seat = m_seat->wlr();
    const bool seatKeyboardRemoved = wlr_seat_get_keyboard(seat) == keyboard->wlr();
    const bool sourceRemoved = m_keyboardLayoutSource == keyboard;
    if (m_keyboardInputSource == keyboard) {
      m_keyboardInputSource = nullptr;
    }
    if (m_keyboardLeds != nullptr) {
      m_keyboardLeds->remove(keyboard->wlr());
    }
    std::erase_if(m_keyboards, [keyboard](const std::unique_ptr<Keyboard>& entry) { return entry.get() == keyboard; });
    if (seatKeyboardRemoved) {
      wlr_keyboard* replacement = m_keyboardInputSource != nullptr ? m_keyboardInputSource->wlr() : nullptr;
      if (replacement == nullptr) {
        for (const auto& entry : m_keyboards) {
          if (entry->wlr()->keymap != nullptr) {
            replacement = entry->wlr();
            break;
          }
        }
      }
      // Detach wlroots' later destroy listener so it cannot clear the replacement.
      wlr_seat_set_keyboard(seat, replacement);
      // Publish the replacement keymap before its masks, or neutralize the
      // pointer-only client before removing the final keyboard capability.
      m_seat->notifyPointerModifiers(replacement == nullptr);
    }
    if (sourceRemoved) {
      m_keyboardLayoutSource = nullptr;
      for (const auto& entry : m_keyboards) {
        if (!entry->virtualDevice()) {
          m_keyboardLayoutSource = entry.get();
          break;
        }
      }
      notifyKeyboardLayoutIpc();
    }
    updateSeatCapabilities();
  }

  void Server::removeView(View* view) {
    if (view == nullptr) {
      return;
    }
    for (const auto& output : m_outputs) {
      output->forgetHdrView(view);
    }
    const bool hadKeyboardFocus = m_seat->wlr()->keyboard_state.focused_surface == view->rootSurface();
    if (m_scratchpadManager != nullptr) {
      m_scratchpadManager->remove(view);
    }
    View* replacement = nullptr;
    Output* output = nullptr;
    if (Workspace* workspace = view->workspace()) {
      if (workspace->group() != nullptr) {
        output = workspace->group()->output();
      }
      replacement = workspace->removeView(view);
      view->detachWorkspace();
    }
    const bool restoreAfterRemoval = view->displacedHome().has_value();
    m_cursor->forgetView(view);
    m_focus.forgetView(view);
    m_registry.remove(view);
    if (restoreAfterRemoval) {
      scheduleDisplacedViewRestore();
    }
    if (hadKeyboardFocus) {
      notifyKeyboardClearFocus();
      // A scratchpad's replacement can be a window its single-window mode is not showing.
      if (replacement != nullptr && replacement->onActiveWorkspace()) {
        focusView(replacement);
      } else {
        refocus(output);
      }
    }
  }

  void Server::removeLayerSurface(LayerSurface* layerSurface, wlr_output* output) {
    std::erase_if(m_layerSurfaces, [layerSurface](const std::unique_ptr<LayerSurface>& entry) {
      return entry.get() == layerSurface;
    });
    arrangeLayers(output);
    scheduleIpcLayersEvent();
  }

  void Server::onOutputManagerApply(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerApply);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), false);
  }

  void Server::onOutputManagerTest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_outputManagerTest);
    self->applyOutputManagerConfig(static_cast<wlr_output_configuration_v1*>(data), true);
  }

  void Server::onOutputLayoutChange(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_outputLayoutChange);
    self->markDirty(Dirty::Backdrop);
    // A neighbour appearing, moving, or resizing changes where every output's content clip has to sit, and the clip is
    // refreshed from arrangeLayers.
    for (const auto& output : self->m_outputs) {
      output->markDirty(Dirty::LayerArrange);
    }
    if (!self->m_deferOutputManagerConfig) {
      self->updateOutputManagerConfig();
    }
    self->m_cursor->handleOutputLayoutChange();
    if (self->m_xwayland != nullptr) {
      self->m_xwayland->handleOutputLayoutChange();
    }
    if (self->m_eisInput != nullptr) {
      self->m_eisInput->updateOutputs();
    }
    if (self->m_inputCapture != nullptr) {
      self->m_inputCapture->updateOutputs();
    }
  }

  void Server::updateOutputManagerConfig() {
    // Every output state change that output management publishes also changes the IPC output listing.
    scheduleIpcOutputsEvent();
    if (m_inputCapture != nullptr && !m_deferOutputManagerConfig) {
      m_inputCapture->updateOutputs();
    }
    if (m_outputManager == nullptr || m_deferOutputManagerConfig) {
      return;
    }
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(cfg, output->wlr());
      // Physical DPMS is not logical disablement. Protocol-disabled heads are
      // absent from the desktop; DPMS-off heads remain mapped there.
      head->state.enabled = output->desktopEnabled();
      if (wlr_output_layout_output* lo = wlr_output_layout_get(m_outputLayout, output->wlr())) {
        head->state.x = lo->x;
        head->state.y = lo->y;
      }
    }
    wlr_output_manager_v1_set_configuration(m_outputManager, cfg);
  }

  bool Server::initialOutputEnabled(const Output& output) {
    if (const std::optional<bool> override = m_outputEnableOverrides.resolve(output.identity())) {
      return *override;
    }
    return output.configuredEnabled();
  }

  void Server::rememberOutputEnableOverride(const Output& output, bool enabled) {
    m_outputEnableOverrides.remember(output.identity(), enabled);
  }

  bool Server::commitOutputEnabled(Output& target, bool enabled) {
    wlr_output_configuration_v1* config = wlr_output_configuration_v1_create();
    for (const auto& output : m_outputs) {
      wlr_output_configuration_head_v1* head = wlr_output_configuration_head_v1_create(config, output->wlr());
      head->state.enabled = output.get() == &target ? enabled : output->desktopEnabled();
      const wlr_box box = output->layoutBox();
      head->state.x = box.x;
      head->state.y = box.y;
    }
    return applyOutputManagerConfig(config, false);
  }

  bool Server::setOutputEnabled(Output& output, bool enabled) {
    return output.desktopEnabled() == enabled || commitOutputEnabled(output, enabled);
  }

  bool Server::applyOutputManagerConfig(wlr_output_configuration_v1* config, bool testOnly) {
    size_t statesLen = 0;
    wlr_backend_output_state* states = wlr_output_configuration_v1_build_state(config, &statesLen);
    if (states == nullptr) {
      wlr_output_configuration_v1_send_failed(config);
      wlr_output_configuration_v1_destroy(config);
      return false;
    }

    struct RequestedHead {
      wlr_output_configuration_head_v1* head = nullptr;
      Output* output = nullptr;
      bool wasDesktopEnabled = false;
    };
    std::vector<RequestedHead> requested;
    wlr_output_configuration_head_v1* head = nullptr;
    wl_list_for_each(head, &config->heads, link) {
      if (Output* output = outputFromWlr(head->state.output)) {
        requested.push_back({.head = head, .output = output, .wasDesktopEnabled = output->desktopEnabled()});
      }
    }

    // Output management describes logical desktop membership, while DPMS is
    // physical power. Keep an already sleeping logical output asleep. Its
    // advertised backend properties remain available for complete client
    // transactions, but reject changes that cannot be applied while asleep.
    bool sleepingStateValid = true;
    for (size_t i = 0; i < statesLen; ++i) {
      Output* output = outputFromWlr(states[i].output);
      if (output == nullptr || !output->desktopEnabled() || !output->dpmsOff() || !states[i].base.enabled) {
        continue;
      }
      if (!outputStateMatchesCurrentBackend(states[i].base, *states[i].output)) {
        kLog.warn("rejecting output-management property changes for DPMS-off output '{}'", states[i].output->name);
        sleepingStateValid = false;
        continue;
      }
      wlr_output_state_finish(&states[i].base);
      wlr_output_state_init(&states[i].base);
      wlr_output_state_set_enabled(&states[i].base, false);
    }

    struct SceneRectDestroy {
      void operator()(wlr_scene_rect* rect) const {
        if (rect != nullptr) {
          wlr_scene_node_destroy(&rect->node);
        }
      }
    };
    std::vector<std::unique_ptr<wlr_scene_rect, SceneRectDestroy>> configuredFrameMasks;
    const auto buildSceneStates = [this, &configuredFrameMasks](
                                      wlr_output_swapchain_manager& manager, wlr_backend_output_state* pending,
                                      size_t pendingLen
                                  ) {
      configuredFrameMasks.clear();
      for (size_t i = 0; i < pendingLen; ++i) {
        Output* output = outputFromWlr(pending[i].output);
        if (output == nullptr) {
          return false;
        }
        const bool enabled = (pending[i].base.committed & WLR_OUTPUT_STATE_ENABLED) != 0 ? pending[i].base.enabled
                                                                                         : pending[i].output->enabled;
        const bool unbound = wlr_output_layout_get(m_outputLayout, pending[i].output) == nullptr;
        if (enabled && (m_sessionLocked || unbound)) {
          wlr_scene_rect* mask = output->createConfiguredFrameMask(pending[i].base);
          if (mask == nullptr) {
            return false;
          }
          configuredFrameMasks.emplace_back(mask);
        }
        // This frame is built without the reveal pair, so resume native slide first.
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->abandonReveal();
        }
        // The pending mode, scale or transform may resize the optimized blur cache.
        output->markBlurBackgroundDirty();
        wlr_scene_output_state_options options{};
        options.swapchain = wlr_output_swapchain_manager_get_swapchain(&manager, pending[i].output);
        // Test frames must carry the same supplied transform as regular frames
        // or the built state silently drops SDR gamut mapping.
        options.color_transform = output->stagedSdrGamutTransform();
        if (!wlr_scene_output_build_state(output->sceneOutput(), &pending[i].base, &options)) {
          kLog.error("failed to build output-management scene state for '{}'", pending[i].output->name);
          return false;
        }
      }
      return true;
    };

    const auto commitSceneStates = [this](wlr_backend_output_state* pending, size_t pendingLen) {
      std::vector<std::unique_ptr<Output::SceneCommit>> observations;
      observations.reserve(pendingLen);
      for (size_t i = 0; i < pendingLen; ++i) {
        if (Output* output = outputFromWlr(pending[i].output)) {
          observations.push_back(std::make_unique<Output::SceneCommit>(*output, pending[i].base));
        }
      }
      // Each output's successful commit event is authoritative even if a later child backend fails the group.
      return wlr_backend_commit(m_backend, pending, pendingLen);
    };

    struct BackendSnapshot {
      wlr_output* output = nullptr;
      bool enabled = false;
      wlr_output_mode* mode = nullptr;
      int width = 0;
      int height = 0;
      int refresh = 0;
      float scale = 1.0F;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
      bool adaptiveSyncSupported = false;
      bool adaptiveSyncEnabled = false;
    };
    const auto stageSnapshot = [](wlr_output_state& state, const BackendSnapshot& snapshot, bool enabled) {
      wlr_output_state_set_enabled(&state, enabled);
      if (!enabled) {
        return;
      }
      if (snapshot.mode != nullptr) {
        wlr_output_state_set_mode(&state, snapshot.mode);
      } else {
        wlr_output_state_set_custom_mode(&state, snapshot.width, snapshot.height, snapshot.refresh);
      }
      wlr_output_state_set_scale(&state, snapshot.scale);
      wlr_output_state_set_transform(&state, snapshot.transform);
      if (snapshot.adaptiveSyncSupported) {
        wlr_output_state_set_adaptive_sync_enabled(&state, snapshot.adaptiveSyncEnabled);
      }
    };

    wlr_output_swapchain_manager swapchainManager{};
    wlr_output_swapchain_manager_init(&swapchainManager, m_backend);
    bool swapchainManagerFinished = false;
    bool ok = sleepingStateValid && wlr_output_swapchain_manager_prepare(&swapchainManager, states, statesLen);
    bool commitAttempted = false;
    std::vector<BackendSnapshot> snapshots;
    std::vector<wlr_backend_output_state> rollbackStates;
    if (ok && !testOnly) {
      snapshots.resize(statesLen);
      rollbackStates.resize(statesLen);
      for (size_t i = 0; i < statesLen; ++i) {
        wlr_output* output = states[i].output;
        BackendSnapshot& snapshot = snapshots[i];
        snapshot = {
            .output = output,
            .enabled = output->enabled,
            .mode = output->current_mode,
            .width = output->width,
            .height = output->height,
            .refresh = output->refresh,
            .scale = output->scale,
            .transform = output->transform,
            .adaptiveSyncSupported = output->adaptive_sync_supported,
            .adaptiveSyncEnabled = output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED,
        };
        wlr_backend_output_state& rollback = rollbackStates[i];
        rollback.output = output;
        wlr_output_state_init(&rollback.base);
        stageSnapshot(rollback.base, snapshot, snapshot.enabled);
      }

      ok = buildSceneStates(swapchainManager, states, statesLen);
      if (ok) {
        // Commits can synchronously emit layout changes for mode, scale, and
        // transform updates. Suppress those partial configurations until the
        // logical layout transaction is complete.
        m_deferOutputManagerConfig = true;
        commitAttempted = true;
        ok = commitSceneStates(states, statesLen);
        if (ok) {
          wlr_output_swapchain_manager_apply(&swapchainManager);
        }
      }

      if (!ok && commitAttempted) {
        wlr_output_swapchain_manager_finish(&swapchainManager);
        swapchainManagerFinished = true;
        for (size_t i = 0; i < statesLen; ++i) {
          wlr_output_state_finish(&states[i].base);
          wlr_output_state_init(&states[i].base);
        }

        wlr_output_swapchain_manager rollbackManager{};
        wlr_output_swapchain_manager_init(&rollbackManager, m_backend);
        bool restoredAsGroup =
            wlr_output_swapchain_manager_prepare(&rollbackManager, rollbackStates.data(), rollbackStates.size());
        if (restoredAsGroup) {
          restoredAsGroup = buildSceneStates(rollbackManager, rollbackStates.data(), rollbackStates.size())
              && commitSceneStates(rollbackStates.data(), rollbackStates.size());
        }
        if (restoredAsGroup) {
          wlr_output_swapchain_manager_apply(&rollbackManager);
        }
        wlr_output_swapchain_manager_finish(&rollbackManager);

        // Release any buffers built from the grouped rollback swapchains
        // before trying a one-output recovery path.
        for (wlr_backend_output_state& rollback : rollbackStates) {
          wlr_output_state_finish(&rollback.base);
        }
        rollbackStates.clear();

        const auto restoreEnabled = [this, &buildSceneStates, &commitSceneStates,
                                     &stageSnapshot](const BackendSnapshot& snapshot) {
          wlr_backend_output_state restore{};
          restore.output = snapshot.output;
          wlr_output_state_init(&restore.base);
          stageSnapshot(restore.base, snapshot, true);

          wlr_output_swapchain_manager manager{};
          wlr_output_swapchain_manager_init(&manager, m_backend);
          bool restored = wlr_output_swapchain_manager_prepare(&manager, &restore, 1);
          if (restored) {
            restored = buildSceneStates(manager, &restore, 1) && commitSceneStates(&restore, 1);
          }
          if (restored) {
            wlr_output_swapchain_manager_apply(&manager);
          }
          wlr_output_swapchain_manager_finish(&manager);
          wlr_output_state_finish(&restore.base);
          return restored;
        };

        // A successful child-backend commit can change the remembered mode of
        // an output which was disabled before the transaction. Restore each
        // such head alone and disable it immediately, avoiding resource
        // pressure from temporarily enabling several dormant heads at once.
        const auto restoreDormant = [&restoreEnabled, &stageSnapshot](const BackendSnapshot& snapshot) {
          wlr_output_state expected{};
          wlr_output_state_init(&expected);
          stageSnapshot(expected, snapshot, true);
          bool restored = (snapshot.mode == nullptr && (snapshot.width <= 0 || snapshot.height <= 0))
              || outputStateMatchesCurrentBackend(expected, *snapshot.output)
              || restoreEnabled(snapshot);
          wlr_output_state_finish(&expected);

          if (snapshot.output->enabled) {
            wlr_output_state disabled{};
            wlr_output_state_init(&disabled);
            wlr_output_state_set_enabled(&disabled, false);
            restored = wlr_output_commit_state(snapshot.output, &disabled) && restored;
            wlr_output_state_finish(&disabled);
          }
          return restored;
        };

        bool restoredIndividually = restoredAsGroup;
        if (restoredAsGroup) {
          for (const BackendSnapshot& snapshot : snapshots) {
            if (!snapshot.enabled && !restoreDormant(snapshot)) {
              restoredIndividually = false;
            }
          }
        } else {
          restoredIndividually = true;
          for (const BackendSnapshot& snapshot : snapshots) {
            if (!snapshot.enabled && !restoreDormant(snapshot)) {
              restoredIndividually = false;
            }
          }
          for (const BackendSnapshot& snapshot : snapshots) {
            if (snapshot.enabled && !restoreEnabled(snapshot)) {
              restoredIndividually = false;
            }
          }
        }

        if (restoredIndividually) {
          if (!restoredAsGroup) {
            kLog.warn("restored a partial output-management commit one output at a time");
          }
        } else {
          kLog.error("failed to restore all outputs after a partial output-management commit");
        }
      }
    }

    if (ok && !testOnly) {
      // Make logical enablement authoritative before any callback can refresh
      // configured output policy and accidentally revive a disabled head.
      for (const RequestedHead& entry : requested) {
        rememberOutputEnableOverride(*entry.output, entry.head->state.enabled);
        entry.output->adoptOutputManagerEnabled(entry.head->state.enabled);
      }

      m_cursor->cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      m_overview->forceClose();
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }

      // Layout mutations emit synchronously. Add every destination before
      // removing sources, then publish only the finished transaction.
      for (const RequestedHead& entry : requested) {
        if (entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }
      for (const RequestedHead& entry : requested) {
        if (!entry.head->state.enabled) {
          entry.output->applyOutputManagerLayout(entry.head->state.x, entry.head->state.y);
        }
      }

      for (const RequestedHead& entry : requested) {
        if (!entry.wasDesktopEnabled || entry.head->state.enabled) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != entry.output && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        reassignOutputViews(entry.output, fallback);
      }
      scheduleDisplacedViewRestore();
      markDirty(Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
      if (m_sessionLocked) {
        updateLockBlank();
      }
      updateIdleInhibit();
      updateColorPreferences();
      refocus();
      refreshSurfaceScales();
    }
    if (commitAttempted) {
      m_deferOutputManagerConfig = false;
    }

    if (!swapchainManagerFinished) {
      wlr_output_swapchain_manager_finish(&swapchainManager);
    }
    for (size_t i = 0; i < statesLen; ++i) {
      wlr_output_state_finish(&states[i].base);
    }
    for (wlr_backend_output_state& rollback : rollbackStates) {
      wlr_output_state_finish(&rollback.base);
    }
    free(states);
    if (ok) {
      wlr_output_configuration_v1_send_succeeded(config);
    } else {
      wlr_output_configuration_v1_send_failed(config);
    }
    wlr_output_configuration_v1_destroy(config);

    if (commitAttempted) {
      updateOutputManagerConfig();
    }
    return ok;
  }

  void Server::onToplevelCaptureRequest(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_toplevelCaptureRequest);
    auto* request = static_cast<wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request*>(data);

    if (request->toplevel_handle == nullptr || request->toplevel_handle->data == nullptr) {
      wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
      return;
    }
    auto* view = static_cast<View*>(request->toplevel_handle->data);

    if (view->captureBlocked()) {
      wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
      return;
    }

    View::CaptureScaleClient& scaleClient = view->captureScaleClient(request->client);
    const bool privateSource = scaleClient.controller;
    wl_client* sourceClient = privateSource ? request->client : nullptr;
    auto existing = std::ranges::find_if(view->m_captureSources, [sourceClient](const auto& capture) {
      return capture->client == sourceClient && !capture->revoked;
    });
    View::CaptureSource* capture = existing != view->m_captureSources.end() ? existing->get() : nullptr;
    if (capture == nullptr) {
      // Retain reusable source resources and live sessions, but reclaim abandoned
      // sources before allocating another scene output.
      for (size_t i = 0; i < view->m_captureSources.size();) {
        if (!umbrielfx_scene_capture_source_destroy_if_unused(view->m_captureSources[i]->source)) {
          ++i;
        }
      }
      wlr_scene_tree* captureTree = view->captureTree();
      if (captureTree == nullptr) {
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
        return;
      }
      const bool hasSharedSource = std::ranges::any_of(view->m_captureSources, [](const auto& source) {
        return source->client == nullptr && !source->revoked;
      });
      if (privateSource
          && !hasSharedSource
          && wl_list_length(&view->m_captureScene->outputs) >= UMBRIELFX_SCENE_CAPTURE_MAX_OUTPUTS - 1) {
        kLog.warn("window capture source limit reached; reserving a source for native capture");
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
        return;
      }
      auto entry = std::make_unique<View::CaptureSource>();
      entry->view = view;
      entry->client = sourceClient;
      entry->factor = privateSource ? scaleClient.factor : 1.0F;
      entry->source = wlr_ext_image_capture_source_v1_create_with_scene_node(
          &captureTree->node, wl_display_get_event_loop(self->m_display), self->m_allocator, self->m_renderer
      );
      if (entry->source == nullptr) {
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
        return;
      }
      entry->sourceDestroy.notify = View::onCaptureSourceDestroy;
      wl_signal_add(&entry->source->events.destroy, &entry->sourceDestroy);
      if (entry->client != nullptr) {
        entry->clientDestroy.notify = View::onCaptureClientDestroy;
        wl_client_add_destroy_listener(entry->client, &entry->clientDestroy);
      }
      capture = entry.get();
      view->m_captureSources.push_back(std::move(entry));
    }

    scaleClient.sourceRequested = true;
    view->syncCaptureClip();

    if (Output* output = view->currentOutput()) {
      umbrielfx_scene_capture_source_set_scale(capture->source, output->wlr()->scale * capture->factor);
    }

    wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, capture->source);
  }
} // namespace umbriel
