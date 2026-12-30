#include "input/capture_devices.h"

#include "core/log.h"
#include "input/keyboards.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <libeis.h>
#include <limits>
#include <string>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("input-capture");
  } // namespace

  struct CaptureDevices::KeyboardDevice {
    const wlr_keyboard* source = nullptr;
    eis_device* handle = nullptr;
    std::string keymap;
    std::unordered_set<uint32_t> keys;

    KeyboardDevice() = default;
    KeyboardDevice(const KeyboardDevice&) = delete;
    KeyboardDevice& operator=(const KeyboardDevice&) = delete;
    ~KeyboardDevice() {
      if (handle != nullptr) {
        eis_device_remove(handle);
        eis_device_unref(handle);
      }
    }

    void sendModifiers() const {
      const auto& mods = source->modifiers;
      eis_device_keyboard_send_xkb_modifiers(handle, mods.depressed, mods.latched, mods.locked, mods.group);
    }
  };

  struct CaptureDevices::PointerDevice {
    eis_device* handle = nullptr;
    std::unordered_set<uint32_t> buttons;

    explicit PointerDevice(eis_device* handle) : handle(handle) {}
    PointerDevice(const PointerDevice&) = delete;
    PointerDevice& operator=(const PointerDevice&) = delete;
    ~PointerDevice() {
      eis_device_remove(handle);
      eis_device_unref(handle);
    }
  };

  CaptureDevices::CaptureDevices(
      wl_event_loop* loop, const CaptureSources& sources, const Keyboards& keyboards, Hooks hooks
  )
      : m_loop(loop), m_sources(sources), m_keyboardState(keyboards), m_hooks(std::move(hooks)) {}

  CaptureDevices::~CaptureDevices() {
    if (m_eventSource != nullptr) {
      wl_event_source_remove(m_eventSource);
    }
    close();
    if (m_context != nullptr) {
      eis_unref(m_context);
    }
  }

  int CaptureDevices::connect(uint32_t capabilities) {
    if (m_context != nullptr) {
      return -1;
    }
    eis* context = eis_new(this);
    if (context == nullptr) {
      return -1;
    }
    const int fd = eis_setup_backend_fd(context) == 0 ? eis_backend_fd_add_client(context) : -1;
    if (fd < 0) {
      eis_unref(context);
      return -1;
    }
    m_eventSource = wl_event_loop_add_fd(
        m_loop, eis_get_fd(context), WL_EVENT_READABLE,
        [](int, uint32_t, void* data) -> int {
          static_cast<CaptureDevices*>(data)->dispatch();
          return 0;
        },
        this
    );
    if (m_eventSource == nullptr) {
      ::close(fd);
      eis_unref(context);
      return -1;
    }
    m_context = context;
    m_capabilities = capabilities;
    return fd;
  }

  void CaptureDevices::close() {
    m_closed = true;
    m_keyboards.clear();
    m_pointer.reset();
    if (m_seat != nullptr) {
      eis_seat_set_user_data(m_seat, nullptr);
      eis_seat_remove(m_seat);
      eis_seat_unref(m_seat);
      m_seat = nullptr;
    }
    if (m_client != nullptr) {
      eis_client_set_user_data(m_client, nullptr);
      eis_client_disconnect(m_client);
      eis_client_unref(m_client);
      m_client = nullptr;
    }
    m_keyboardBound = m_pointerBound = m_buttonsBound = m_scrollBound = false;
  }

  bool CaptureDevices::ready() const {
    return m_client != nullptr
        && m_seat != nullptr
        && ((m_capabilities & kCaptureKeyboard) == 0 || m_keyboardBound)
        && ((m_capabilities & kCapturePointer) == 0 || m_pointer != nullptr);
  }

  void CaptureDevices::dispatch() {
    eis_dispatch(m_context);
    while (eis_event* event = eis_get_event(m_context)) {
      handleEvent(event);
      eis_event_unref(event);
    }
  }

  void CaptureDevices::handleConnect(eis_client* candidate) {
    if (m_closed || m_client != nullptr || candidate == nullptr || eis_client_is_sender(candidate)) {
      if (candidate != nullptr) {
        eis_client_disconnect(candidate);
      }
      if (!m_closed && m_client == nullptr) {
        m_hooks.lost();
      }
      return;
    }
    m_client = eis_client_ref(candidate);
    eis_client_set_user_data(m_client, this);
    eis_client_connect(m_client);
    m_seat = eis_client_new_seat(m_client, "Umbriel capture");
    if (m_seat == nullptr) {
      m_hooks.lost();
      return;
    }
    if ((m_capabilities & kCaptureKeyboard) != 0) {
      eis_seat_configure_capability(m_seat, EIS_DEVICE_CAP_KEYBOARD);
    }
    if ((m_capabilities & kCapturePointer) != 0) {
      for (const auto cap : {EIS_DEVICE_CAP_POINTER, EIS_DEVICE_CAP_BUTTON, EIS_DEVICE_CAP_SCROLL}) {
        eis_seat_configure_capability(m_seat, cap);
      }
    }
    eis_seat_add(m_seat);
  }

  void CaptureDevices::handleEvent(eis_event* event) {
    const auto type = eis_event_get_type(event);
    eis_client* sender = eis_event_get_client(event);
    if (type == EIS_EVENT_CLIENT_CONNECT) {
      handleConnect(sender);
      return;
    }
    if (sender == nullptr || sender != m_client) {
      return;
    }
    if (type == EIS_EVENT_CLIENT_DISCONNECT) {
      m_hooks.lost();
    } else if (type == EIS_EVENT_SEAT_BIND) {
      if (m_activation) {
        m_hooks.interrupted();
      }
      m_keyboards.clear();
      m_pointer.reset();
      m_keyboardBound =
          (m_capabilities & kCaptureKeyboard) != 0 && eis_event_seat_has_capability(event, EIS_DEVICE_CAP_KEYBOARD);
      m_pointerBound =
          (m_capabilities & kCapturePointer) != 0 && eis_event_seat_has_capability(event, EIS_DEVICE_CAP_POINTER);
      m_buttonsBound = m_pointerBound && eis_event_seat_has_capability(event, EIS_DEVICE_CAP_BUTTON);
      m_scrollBound = m_pointerBound && eis_event_seat_has_capability(event, EIS_DEVICE_CAP_SCROLL);
      createPointer();
      for (wlr_keyboard* keyboard : m_sources.keyboards) {
        addKeyboard(keyboard);
      }
    } else if (type == EIS_EVENT_DEVICE_CLOSED) {
      m_hooks.interrupted();
      const eis_device* device = eis_event_get_device(event);
      if (m_pointer != nullptr && m_pointer->handle == device) {
        m_pointer.reset();
      } else {
        std::erase_if(m_keyboards, [device](const auto& keyboard) { return keyboard->handle == device; });
      }
    }
  }

  CaptureDevices::KeyboardDevice* CaptureDevices::deviceFor(const wlr_keyboard* keyboard) const {
    const auto found =
        std::ranges::find_if(m_keyboards, [keyboard](const auto& device) { return device->source == keyboard; });
    return found != m_keyboards.end() ? found->get() : nullptr;
  }

  bool CaptureDevices::hasKeyboard(const wlr_keyboard* keyboard) const { return deviceFor(keyboard) != nullptr; }

  bool CaptureDevices::hasCurrentKeymap(const wlr_keyboard* keyboard) const {
    const KeyboardDevice* device = deviceFor(keyboard);
    return device != nullptr && keyboard->keymap_string != nullptr && device->keymap == keyboard->keymap_string;
  }

  void CaptureDevices::removeKeyboard(const wlr_keyboard* keyboard) {
    std::erase_if(m_keyboards, [keyboard](const auto& device) { return device->source == keyboard; });
  }

  void CaptureDevices::addKeyboard(wlr_keyboard* keyboard) {
    if (m_seat == nullptr
        || !m_keyboardBound
        || keyboard == nullptr
        || keyboard->keymap == nullptr
        || keyboard->keymap_fd < 0
        || hasKeyboard(keyboard)) {
      return;
    }
    auto device = std::make_unique<KeyboardDevice>();
    device->source = keyboard;
    device->keymap = keyboard->keymap_string != nullptr ? keyboard->keymap_string : "";
    device->handle = eis_seat_new_device(m_seat);
    if (device->handle == nullptr) {
      return;
    }
    eis_device_configure_type(device->handle, EIS_DEVICE_TYPE_VIRTUAL);
    eis_device_configure_name(device->handle, "Umbriel captured keyboard");
    eis_device_configure_capability(device->handle, EIS_DEVICE_CAP_KEYBOARD);
    eis_keymap* keymap =
        eis_device_new_keymap(device->handle, EIS_KEYMAP_TYPE_XKB, keyboard->keymap_fd, keyboard->keymap_size);
    if (keymap == nullptr) {
      eis_device_unref(device->handle);
      device->handle = nullptr;
      return;
    }
    eis_keymap_add(keymap);
    eis_keymap_unref(keymap);
    eis_device_add(device->handle);
    eis_device_resume(device->handle);
    if (m_activation) {
      beginKeyboard(*device);
    }
    m_keyboards.push_back(std::move(device));
  }

  void CaptureDevices::replacePointer() {
    m_pointer.reset();
    createPointer();
  }

  void CaptureDevices::createPointer() {
    if (m_seat == nullptr || !m_pointerBound || m_pointer != nullptr || m_sources.zones.empty()) {
      return;
    }
    eis_device* device = eis_seat_new_device(m_seat);
    if (device == nullptr) {
      return;
    }
    auto pointer = std::make_unique<PointerDevice>(device);
    eis_device_configure_type(device, EIS_DEVICE_TYPE_VIRTUAL);
    eis_device_configure_name(device, "Umbriel captured pointer");
    eis_device_configure_capability(device, EIS_DEVICE_CAP_POINTER);
    if (m_buttonsBound) {
      eis_device_configure_capability(device, EIS_DEVICE_CAP_BUTTON);
    }
    if (m_scrollBound) {
      eis_device_configure_capability(device, EIS_DEVICE_CAP_SCROLL);
    }
    // EI regions describe relative pointer geometry too. Their offsets are
    // unsigned, so preserve the logical layout in a separate desktop origin.
    int32_t minimumX = m_sources.zones.front().x;
    int32_t minimumY = m_sources.zones.front().y;
    for (const auto& zone : m_sources.zones) {
      minimumX = std::min(minimumX, zone.x);
      minimumY = std::min(minimumY, zone.y);
    }
    for (const auto& zone : m_sources.zones) {
      const uint64_t x = static_cast<int64_t>(zone.x) - minimumX;
      const uint64_t y = static_cast<int64_t>(zone.y) - minimumY;
      constexpr uint32_t maximum = std::numeric_limits<uint32_t>::max();
      if (x > maximum - zone.width || y > maximum - zone.height) {
        kLog.error("input capture layout exceeds EI region coordinates");
        return;
      }
      eis_region* region = eis_device_new_region(device);
      if (region == nullptr) {
        kLog.error("failed to allocate an input capture EI region");
        return;
      }
      eis_region_set_offset(region, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      eis_region_set_size(region, zone.width, zone.height);
      eis_region_set_physical_scale(region, zone.physicalScale);
      eis_region_add(region);
      eis_region_unref(region);
    }
    eis_device_add(device);
    eis_device_resume(device);
    m_pointer = std::move(pointer);
  }

  void CaptureDevices::beginKeyboard(KeyboardDevice& keyboard) {
    eis_device_start_emulating(keyboard.handle, *m_activation);
    for (size_t index = 0; index < keyboard.source->num_keycodes; ++index) {
      const uint32_t code = keyboard.source->keycodes[index];
      if (!m_keyboardState.keyConsumed(keyboard.source, code) && keyboard.keys.insert(code).second) {
        eis_device_keyboard_key(keyboard.handle, code, true);
      }
    }
    eis_device_frame(keyboard.handle, eis_now(m_context));
    keyboard.sendModifiers();
  }

  void CaptureDevices::begin(uint32_t activation) {
    m_activation = activation;
    if (m_pointer != nullptr) {
      eis_device_start_emulating(m_pointer->handle, activation);
    }
    for (const auto& keyboard : m_keyboards) {
      beginKeyboard(*keyboard);
    }
  }

  void CaptureDevices::end() {
    m_activation.reset();
    for (const auto& keyboard : m_keyboards) {
      for (const uint32_t code : keyboard->keys) {
        eis_device_keyboard_key(keyboard->handle, code, false);
      }
      keyboard->keys.clear();
      eis_device_frame(keyboard->handle, eis_now(m_context));
      eis_device_keyboard_send_xkb_modifiers(keyboard->handle, 0, 0, 0, 0);
      eis_device_stop_emulating(keyboard->handle);
    }
    if (m_pointer == nullptr) {
      return;
    }
    if (m_buttonsBound) {
      for (const uint32_t button : m_pointer->buttons) {
        eis_device_button_button(m_pointer->handle, button, false);
      }
    }
    m_pointer->buttons.clear();
    if (m_scrollBound) {
      eis_device_scroll_stop(m_pointer->handle, true, true);
    }
    eis_device_frame(m_pointer->handle, eis_now(m_context));
    eis_device_stop_emulating(m_pointer->handle);
  }

  void CaptureDevices::sendKey(const wlr_keyboard* keyboard, uint32_t keycode, bool pressed) {
    KeyboardDevice* device = deviceFor(keyboard);
    if (device != nullptr && (pressed ? device->keys.insert(keycode).second : device->keys.erase(keycode) != 0)) {
      eis_device_keyboard_key(device->handle, keycode, pressed);
      eis_device_frame(device->handle, eis_now(m_context));
    }
  }

  void CaptureDevices::sendModifiers(const wlr_keyboard* keyboard) {
    if (const KeyboardDevice* device = deviceFor(keyboard)) {
      device->sendModifiers();
    }
  }

  void CaptureDevices::sendMotion(double dx, double dy) {
    if (m_pointer != nullptr) {
      eis_device_pointer_motion(m_pointer->handle, dx, dy);
    }
  }

  void CaptureDevices::sendButton(uint32_t button, bool pressed) {
    if (m_pointer != nullptr
        && m_buttonsBound
        && (pressed ? m_pointer->buttons.insert(button).second : m_pointer->buttons.erase(button) != 0)) {
      eis_device_button_button(m_pointer->handle, button, pressed);
    }
  }

  void CaptureDevices::sendAxis(uint32_t orientation, double delta, int32_t discrete) {
    if (m_pointer == nullptr || !m_scrollBound || !std::isfinite(delta)) {
      return;
    }
    const bool horizontal = orientation == WL_POINTER_AXIS_HORIZONTAL_SCROLL;
    if (delta != 0) {
      eis_device_scroll_delta(m_pointer->handle, horizontal ? delta : 0, horizontal ? 0 : delta);
    }
    if (discrete != 0) {
      eis_device_scroll_discrete(m_pointer->handle, horizontal ? discrete : 0, horizontal ? 0 : discrete);
    }
    if (delta == 0 && discrete == 0) {
      eis_device_scroll_stop(m_pointer->handle, horizontal, !horizontal);
    }
  }

  void CaptureDevices::sendFrame() {
    if (m_pointer != nullptr) {
      eis_device_frame(m_pointer->handle, eis_now(m_context));
    }
  }

} // namespace umbriel
