#include "input/keyboard.h"

#include "config/config.h"
#include "core/log.h"
#if UMBRIEL_HAS_XWAYLAND
#include "input/eis.h"
#endif
#include "input/key_router.h"
#include "input/keyboard_layout.h"
#include "input/keyboard_state.h"
#include "input/keyboards.h"
#include "wlr.h"

#include <algorithm>
#include <optional>

namespace umbriel {

  namespace {
    constexpr Logger kLog("keyboard");

    // Scratchpad steps and toggles undo themselves when they repeat.
    bool repeatable(const Keybind& bind) {
      return bind.repeat
          && bind.action != KeybindAction::ScratchpadToggle
          && bind.action != KeybindAction::ScratchpadFocusNext
          && bind.action != KeybindAction::ScratchpadWindowShowNext
          && bind.action != KeybindAction::ScratchpadWindowShowPrevious
          && bind.action != KeybindAction::ScratchpadWindowCycle
          && bind.action != KeybindAction::ScratchpadWindowCyclePrevious;
    }
  } // namespace

  Keyboard::Keyboard(Keyboards& owner, KeyRouter& router, wlr_input_device* device)
      : m_owner(owner), m_router(router), m_keyboard(wlr_keyboard_from_input_device(device)),
        m_virtual(
            wlr_input_device_get_virtual_keyboard(device) != nullptr
#if UMBRIEL_HAS_XWAYLAND
            || EisInput::ownsDevice(device)
#endif
        ),
        m_deviceName(device->name != nullptr ? device->name : "") {
    applyConfig();
    m_pressedKeycodes.insert(m_keyboard->keycodes, m_keyboard->keycodes + m_keyboard->num_keycodes);
    m_modifiers.notify = onModifiers;
    wl_signal_add(&m_keyboard->events.modifiers, &m_modifiers);
    m_key.notify = onKey;
    wl_signal_add(&m_keyboard->events.key, &m_key);
    m_destroy.notify = onDestroy;
    wl_signal_add(&device->events.destroy, &m_destroy);
  }

  Keyboard::~Keyboard() {
    m_router.forget(*this);
    if (m_repeatTimer != nullptr) {
      wl_event_source_remove(m_repeatTimer);
    }
    wl_list_remove(&m_modifiers.link);
    wl_list_remove(&m_key.link);
    wl_list_remove(&m_destroy.link);
  }

  void Keyboard::applyConfig() {
    cancelRepeat();
    if (m_virtual) {
      return;
    }
    const InputConfig& input = config().input;
    const InputConfig::Device* device = input.findDevice(m_deviceName);

    const bool enabled = device != nullptr ? device->enabled.value_or(true) : true;
    libinput_device* libinputDevice =
        wlr_input_device_is_libinput(&m_keyboard->base) ? wlr_libinput_get_device_handle(&m_keyboard->base) : nullptr;
    // A device that is also a pointer, touch, or tablet device has one send-events mode, owned by that device's path.
    const bool sharedDevice = libinputDevice != nullptr
        && (libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_POINTER) != 0
            || libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_TOUCH) != 0
            || libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_TABLET_TOOL) != 0
            || libinput_device_has_capability(libinputDevice, LIBINPUT_DEVICE_CAP_TABLET_PAD) != 0);
    if (libinputDevice != nullptr && !sharedDevice) {
      if ((libinput_device_config_send_events_get_modes(libinputDevice) & LIBINPUT_CONFIG_SEND_EVENTS_DISABLED) != 0) {
        libinput_device_config_send_events_set_mode(
            libinputDevice, enabled ? LIBINPUT_CONFIG_SEND_EVENTS_ENABLED : LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
        );
      } else if (!enabled) {
        kLog.warn("input: '{}' cannot be disabled", m_deviceName);
      }
    }

    const XkbNames names = resolveXkbNames(input.keyboard, device, m_owner.systemKeymap());
    const int repeatRate = device != nullptr && device->repeatRate ? *device->repeatRate : input.keyboard.repeatRate;
    const int repeatDelay =
        device != nullptr && device->repeatDelay ? *device->repeatDelay : input.keyboard.repeatDelay;
    xkb_keymap* keymap = m_owner.compileKeymap(names);
    if (keymap != nullptr) {
      // Restoring lock state emits a synthetic modifiers event. It must not
      // select an inactive keyboard as the user's current input source.
      m_syncingLayout = true;
      const bool applied = setKeyboardKeymapPreservingState(m_keyboard, keymap);
      m_syncingLayout = false;
      if (!applied) {
        wlr_log(WLR_ERROR, "failed to apply keyboard keymap");
      }
      xkb_keymap_unref(keymap);
    } else {
      wlr_log(WLR_ERROR, "failed to create keyboard keymap");
    }
    wlr_keyboard_set_repeat_info(m_keyboard, repeatRate, repeatDelay);
    // A changed keymap starts in group zero; an identical map keeps its state.
    // Record either without treating config reload as a user layout transition.
    m_lastNotifiedLayout = m_keyboard->xkb_state == nullptr
        ? XKB_LAYOUT_INVALID
        : xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
  }

  bool Keyboard::cycleLayout() {
    // A virtual keyboard's keymap belongs to its client, so its groups are not
    // ours to rotate. Same reason applyConfig leaves them alone.
    if (m_virtual || m_keyboard->keymap == nullptr || m_keyboard->xkb_state == nullptr) {
      return false;
    }
    const xkb_layout_index_t count = xkb_keymap_num_layouts(m_keyboard->keymap);
    if (count < 2) {
      return false;
    }
    const xkb_layout_index_t current = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    const xkb_layout_index_t next = (current + 1) % count;
    // Locking the group through wlroots rather than xkbcommon directly is what gets the new group out to clients: it
    // refreshes wlr_keyboard::modifiers and emits the modifiers event the seat forwards.
    wlr_keyboard_notify_modifiers(
        m_keyboard, m_keyboard->modifiers.depressed, m_keyboard->modifiers.latched, m_keyboard->modifiers.locked, next
    );
    const xkb_layout_index_t effective = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    const char* name = xkb_keymap_layout_get_name(m_keyboard->keymap, effective);
    kLog.info(
        "'{}' switched to layout {}/{} ({})", m_deviceName, effective + 1, count, name != nullptr ? name : "unnamed"
    );
    return effective == next;
  }

  void Keyboard::syncLayoutFrom(const Keyboard& source) {
    if (m_virtual
        || m_keyboard->keymap == nullptr
        || m_keyboard->xkb_state == nullptr
        || source.m_virtual
        || source.m_keyboard->keymap == nullptr
        || source.m_keyboard->xkb_state == nullptr) {
      return;
    }
    const xkb_layout_index_t sourceGroup =
        xkb_state_serialize_layout(source.m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    const std::optional<xkb_layout_index_t> targetGroup =
        matchingLayoutGroup(m_keyboard->keymap, source.m_keyboard->keymap, sourceGroup);
    if (targetGroup.has_value()) {
      setLayout(*targetGroup);
    }
  }

  bool Keyboard::setLayoutByName(std::string_view name) {
    if (m_virtual || m_keyboard->keymap == nullptr || m_keyboard->xkb_state == nullptr) {
      return false;
    }
    const std::optional<xkb_layout_index_t> group = layoutGroupNamed(m_keyboard->keymap, name);
    if (!group.has_value()) {
      return false;
    }
    setLayout(*group);
    return true;
  }

  bool Keyboard::setLayoutByIndex(int index) {
    if (m_virtual || m_keyboard->keymap == nullptr || m_keyboard->xkb_state == nullptr) {
      return false;
    }
    const std::optional<xkb_layout_index_t> group = layoutGroupAt(m_keyboard->keymap, index);
    if (!group.has_value()) {
      return false;
    }
    setLayout(*group);
    return true;
  }

  void Keyboard::setLayout(xkb_layout_index_t group) {
    if (m_virtual
        || m_keyboard->keymap == nullptr
        || m_keyboard->xkb_state == nullptr
        || group >= xkb_keymap_num_layouts(m_keyboard->keymap)
        || xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE) == group) {
      return;
    }
    // wlroots emits the modifiers signal synchronously. Keep this synthetic
    // update away from the seat and input-method paths, which must continue to
    // describe the keyboard that produced the real input event.
    m_syncingLayout = true;
    wlr_keyboard_notify_modifiers(
        m_keyboard, m_keyboard->modifiers.depressed, m_keyboard->modifiers.latched, m_keyboard->modifiers.locked, group
    );
    m_syncingLayout = false;
    m_lastNotifiedLayout = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
  }

  void Keyboard::notifyLayoutIfChanged() {
    if (m_virtual || m_keyboard->keymap == nullptr || m_keyboard->xkb_state == nullptr) {
      return;
    }
    const xkb_layout_index_t effective = xkb_state_serialize_layout(m_keyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    if (effective == m_lastNotifiedLayout) {
      return;
    }
    m_lastNotifiedLayout = effective;
    m_owner.layoutChanged(this);
  }

  void Keyboard::onModifiers(wl_listener* listener, void* /*data*/) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_modifiers);
    self->handleModifiers();
  }

  void Keyboard::onKey(wl_listener* listener, void* data) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_key);
    self->handleKey(*static_cast<wlr_keyboard_key_event*>(data));
  }

  void Keyboard::onDestroy(wl_listener* listener, void* /*data*/) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_destroy);
    self->m_owner.remove(self);
  }

  void Keyboard::handleModifiers() {
    const bool synced = m_syncingLayout || m_owner.syncingLocks();
    if (m_router.captureModifiers(*this, synced)) {
      return;
    }
    if (synced) {
      m_owner.layoutSynced(*this);
      return;
    }
    m_owner.modifiersChanged(*this);
    m_router.modifiersChanged();
    notifyLayoutIfChanged();
  }

  void Keyboard::handleKey(const wlr_keyboard_key_event& event) {
    const bool pressed = event.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    const bool fresh = pressed && m_pressedKeycodes.insert(event.keycode).second;
    if (!pressed) {
      m_pressedKeycodes.erase(event.keycode);
    }
    m_router.route(*this, event, fresh);
  }

  bool Keyboard::holdsKeysym(xkb_keysym_t sym) const {
    if (m_keyboard->xkb_state == nullptr) {
      return false;
    }
    return std::ranges::any_of(m_pressedKeycodes, [&](uint32_t code) {
      return xkb_state_key_get_one_sym(m_keyboard->xkb_state, code + 8) == sym;
    });
  }

  void Keyboard::consumeHeldKeys() {
    m_consumedKeycodes.insert(m_keyboard->keycodes, m_keyboard->keycodes + m_keyboard->num_keycodes);
  }

  void Keyboard::releaseHeldKeysTo(wlr_input_method_keyboard_grab_v2& grab) const {
    for (size_t index = 0; index < m_keyboard->num_keycodes; ++index) {
      const uint32_t keycode = m_keyboard->keycodes[index];
      if (!m_consumedKeycodes.contains(keycode)) {
        wlr_input_method_keyboard_grab_v2_send_key(&grab, 0, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
      }
    }
    wlr_keyboard_modifiers neutral{};
    wlr_input_method_keyboard_grab_v2_send_modifiers(&grab, &neutral);
  }

  void Keyboard::armRepeat(const Keybind& bind, uint32_t keycode) {
    const int32_t rate = m_keyboard->repeat_info.rate;
    const int32_t delay = m_keyboard->repeat_info.delay;
    if (!repeatable(bind) || rate <= 0 || delay <= 0) {
      cancelRepeat();
      return;
    }
    m_repeatBind = bind;
    m_repeatKeycode = keycode;
    m_repeatIntervalMs = std::max(1, 1000 / rate);
    if (m_repeatTimer == nullptr) {
      m_repeatTimer = wl_event_loop_add_timer(m_owner.eventLoop(), onRepeatTimer, this);
      if (m_repeatTimer == nullptr) {
        return;
      }
    }
    wl_event_source_timer_update(m_repeatTimer, delay);
    m_repeatArmed = true;
  }

  void Keyboard::cancelRepeat() {
    if (m_repeatArmed) {
      wl_event_source_timer_update(m_repeatTimer, 0);
      m_repeatArmed = false;
    }
  }

  void Keyboard::cancelRepeatOf(uint32_t keycode) {
    if (keycode == m_repeatKeycode) {
      cancelRepeat();
    }
  }

  int Keyboard::onRepeatTimer(void* data) {
    auto* self = static_cast<Keyboard*>(data);
    if (!self->m_repeatArmed) {
      return 0;
    }
    if (!self->m_router.repeat(self->m_repeatBind)) {
      self->cancelRepeat();
      return 0;
    }
    wl_event_source_timer_update(self->m_repeatTimer, self->m_repeatIntervalMs);
    return 0;
  }

} // namespace umbriel
