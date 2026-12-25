#include "input/keyboard.h"

#include "config/config.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/keyboard_layout.h"
#include "input/keyboard_state.h"
#include "input/seat.h"
#include "input/shortcut_keysym.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "overview/overview.h"
#include "server/keyboards.h"
#include "server/overlays.h"
#include "server/server.h"
#include "wlr.h"

#include <algorithm>
#include <optional>

namespace umbriel {

  namespace {
    constexpr Logger kLog("keyboard");

    // Keeps `keycode` out of a focus enter while a focus-changing action runs. Call keep() when the action owns the
    // key and its later release should stay consumed too.
    class ScopedConsumedKey {
    public:
      ScopedConsumedKey(std::unordered_set<uint32_t>& consumed, uint32_t keycode)
          : m_consumed(consumed), m_keycode(keycode), m_wasConsumed(consumed.contains(keycode)) {
        m_consumed.insert(keycode);
      }
      ~ScopedConsumedKey() {
        if (!m_keep && !m_wasConsumed) {
          m_consumed.erase(m_keycode);
        }
      }
      ScopedConsumedKey(const ScopedConsumedKey&) = delete;
      ScopedConsumedKey& operator=(const ScopedConsumedKey&) = delete;
      void keep() { m_keep = true; }

    private:
      std::unordered_set<uint32_t>& m_consumed;
      uint32_t m_keycode = 0;
      bool m_wasConsumed = false;
      bool m_keep = false;
    };
  } // namespace

  Keyboard::Keyboard(Server& server, wlr_input_device* device)
      : m_server(&server), m_keyboard(wlr_keyboard_from_input_device(device)),
        m_virtual(
            wlr_input_device_get_virtual_keyboard(device) != nullptr
            || (server.eisInput() != nullptr && server.eisInput()->ownsDevice(device))
        ),
        m_deviceName(device->name != nullptr ? device->name : "") {
    if (m_virtual) {
      m_server->inputMethodRelay()->canonicalizeOwnedKeyboardKeymap(m_keyboard);
    }
    applyConfig();
    m_pressedKeycodes.insert(m_keyboard->keycodes, m_keyboard->keycodes + m_keyboard->num_keycodes);
    m_modifiers.notify = onModifiers;
    wl_signal_add(&m_keyboard->events.modifiers, &m_modifiers);
    m_key.notify = onKey;
    wl_signal_add(&m_keyboard->events.key, &m_key);
    m_destroy.notify = onDestroy;
    wl_signal_add(&device->events.destroy, &m_destroy);
  }
  void Keyboard::applyConfig() {
    cancelRepeat();
    if (m_virtual) {
      return;
    }
    const Config::Input& input = config().input;
    const Config::Input::Device* device = input.findDevice(m_deviceName);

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

    const XkbNames names = resolveXkbNames(input.keyboard, device, m_server->keyboards().systemKeymap());
    const int repeatRate = device != nullptr && device->repeatRate ? *device->repeatRate : input.keyboard.repeatRate;
    const int repeatDelay =
        device != nullptr && device->repeatDelay ? *device->repeatDelay : input.keyboard.repeatDelay;
    xkb_keymap* keymap = m_server->keyboards().compileKeymap(names);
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
    m_server->keyboards().layoutChanged(this);
  }

  wlr_input_method_keyboard_grab_v2* Keyboard::activeInputMethodGrab() const {
    if (m_server->sessionLocked()) {
      return nullptr;
    }
    return m_server->inputMethodRelay()->grabForKeyboard(m_keyboard);
  }

  Keyboard::~Keyboard() {
    if (GlobalShortcuts* shortcuts = m_server->globalShortcuts()) {
      shortcuts->forgetSource(this);
    }
    if (m_repeatTimer != nullptr) {
      wl_event_source_remove(m_repeatTimer);
      m_repeatTimer = nullptr;
    }
    if (m_modifiers.link.next != nullptr) {
      wl_list_remove(&m_modifiers.link);
      wl_list_remove(&m_key.link);
      wl_list_remove(&m_destroy.link);
    }
  }

  void Keyboard::onModifiers(wl_listener* listener, void* /*data*/) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_modifiers);
    self->handleModifiers();
  }

  void Keyboard::onKey(wl_listener* listener, void* data) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_key);
    self->handleKey(data);
  }

  void Keyboard::onDestroy(wl_listener* listener, void* /*data*/) {
    Keyboard* self;
    self = wl_container_of(listener, self, m_destroy);
    self->handleDestroy();
  }

  void Keyboard::prepareInputCapture(bool ending) {
    cancelRepeat();
    if (ending) {
      for (size_t index = 0; index < m_keyboard->num_keycodes; ++index) {
        m_consumedKeycodes.insert(m_keyboard->keycodes[index]);
      }
      return;
    }
    if (wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab(); grab != nullptr) {
      for (size_t index = 0; index < m_keyboard->num_keycodes; ++index) {
        const uint32_t keycode = m_keyboard->keycodes[index];
        if (!m_consumedKeycodes.contains(keycode)) {
          wlr_input_method_keyboard_grab_v2_send_key(grab, 0, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
        }
      }
      wlr_keyboard_modifiers neutral{};
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &neutral);
    }
  }

  void Keyboard::handleModifiers() {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr && (capture->capabilities() & 1U) != 0) {
      if (!m_syncingLayout && !m_server->keyboards().syncingLocks() && !m_virtual) {
        m_server->keyboards().rememberInputSource(*this);
      }
      if (!m_virtual) {
        capture->captureModifiers(m_keyboard);
      }
      return;
    }
    wlr_seat* seat = m_server->seat()->wlr();
    if (m_syncingLayout || m_server->keyboards().syncingLocks()) {
      m_server->keyboards().refreshLeds();
      // A config reload can remap the seat's current keyboard to a differently
      // ordered matching group. Forward that current state, but never select or
      // forward a sibling keyboard merely because it was synchronized.
      if (wlr_seat_get_keyboard(seat) == m_keyboard) {
        wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab();
        if (grab != nullptr) {
          wlr_input_method_keyboard_grab_v2_set_keyboard(grab, m_keyboard);
          wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &m_keyboard->modifiers);
        } else {
          wlr_seat_keyboard_notify_modifiers(seat, &m_keyboard->modifiers);
        }
        m_server->seat()->notifyPointerModifiers();
      }
      return;
    }
    if (!m_virtual && m_server->eisInput() != nullptr) {
      m_server->eisInput()->updateModifiers(m_keyboard->modifiers);
    }
    m_server->keyboards().rememberInputSource(*this);
    cancelRepeat();
    m_server->notifyIdleActivity();
    wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab();
    if (grab != nullptr) {
      wlr_input_method_keyboard_grab_v2_set_keyboard(grab, m_keyboard);
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &m_keyboard->modifiers);
    } else {
      wlr_seat_set_keyboard(seat, m_keyboard);
      wlr_seat_keyboard_notify_modifiers(seat, &m_keyboard->modifiers);
    }
    // A grabbed keyboard may differ from the seat keyboard. Only forward
    // masks belonging to the keymap already sent to pointer clients.
    if (wlr_seat_get_keyboard(seat) == m_keyboard) {
      m_server->seat()->notifyPointerModifiers();
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->switching()) {
      overview->switcherModifiers(m_server->keyboardModifiers());
    }
    if (m_server->selectingRegion()) {
      m_server->cursor()->updateRegionCursor();
    } else {
      m_server->cursor()->refreshInteractiveCursor();
    }
    notifyLayoutIfChanged();
  }

  bool Keyboard::holdsKeysym(xkb_keysym_t sym) const {
    if (!m_keyboard->xkb_state) {
      return false;
    }
    return std::ranges::any_of(m_pressedKeycodes, [&](uint32_t code) {
      return xkb_state_key_get_one_sym(m_keyboard->xkb_state, code + 8) == sym;
    });
  }

  void Keyboard::handleKey(void* data) {
    auto* event = static_cast<wlr_keyboard_key_event*>(data);
    const bool freshPress =
        event->state == WL_KEYBOARD_KEY_STATE_PRESSED ? m_pressedKeycodes.insert(event->keycode).second : false;
    if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      m_pressedKeycodes.erase(event->keycode);
    }
    bool shortcutConsumed = false;
    if (GlobalShortcuts* shortcuts = m_server->globalShortcuts()) {
      shortcutConsumed =
          shortcuts->observeKey(this, event->keycode, event->time_msec, event->state == WL_KEYBOARD_KEY_STATE_PRESSED);
      if (shortcutConsumed && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        m_consumedKeycodes.insert(event->keycode);
        return;
      }
    }
    if (!freshPress && event->state == WL_KEYBOARD_KEY_STATE_PRESSED && m_server->permissions().swallowsKeyRepeat()) {
      return;
    }
    if (InputCapture* capture = m_server->inputCapture();
        capture != nullptr && (capture->capabilities() & 1U) != 0 && m_virtual) {
      if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        m_consumedKeycodes.insert(event->keycode);
      } else {
        m_consumedKeycodes.erase(event->keycode);
        m_server->pendingReleases().forgetPress(this, event->keycode);
      }
      return;
    }
    m_server->keyboards().rememberInputSource(*this);
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      m_server->notifyInputActivity();
    } else {
      m_server->notifyIdleActivity();
    }
    wlr_seat* seat = m_server->seat()->wlr();

    uint32_t keycode = event->keycode + 8;
    const xkb_keysym_t* syms = nullptr;
    int nsyms = xkb_state_key_get_syms(m_keyboard->xkb_state, keycode, &syms);
    xkb_keymap* keymap = xkb_state_get_keymap(m_keyboard->xkb_state);
    const xkb_layout_index_t layout = xkb_state_key_get_layout(m_keyboard->xkb_state, keycode);
    const uint32_t rawSym = rawShortcutKeysym(keymap, keycode, layout);
    const bool modifierOnly = nsyms > 0 && syms[0] >= XKB_KEY_Shift_L && syms[0] <= XKB_KEY_Hyper_R;

    bool handled = false;
    // An XF86 key can arrive from a dedicated hotkey device while its modifiers are held on the main keyboard. Match
    // against the combined seat-wide state so those chords behave like keys on one device. A virtual keyboard sends
    // its own modifiers, so it uses only those.
    uint32_t modifiers = m_virtual ? wlr_keyboard_get_modifiers(m_keyboard) : m_server->keyboardModifiers(true);
    if (m_virtual && m_server->permissions().blocksVirtualKeyboard()) {
      if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        m_consumedKeycodes.insert(event->keycode);
      } else {
        m_consumedKeycodes.erase(event->keycode);
        m_server->pendingReleases().forgetPress(this, event->keycode);
      }
      return;
    }
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr && capture->active()) {
      cancelRepeat();
      const bool pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
      // Ctrl+Alt+Escape and VT switches stay with the compositor and end capture.
      if (!m_virtual && pressed) {
        const bool escape =
            (modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)) == (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)
            && std::ranges::any_of(std::span(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), [](xkb_keysym_t sym) {
                 return sym == XKB_KEY_Escape;
               });
        bool vt = false;
        for (int index = 0; index < nsyms && !escape; ++index) {
          vt = m_server->handleVtSwitch(syms[index], modifiers) || vt;
        }
        if (escape || vt) {
          capture->suspend();
          m_consumedKeycodes.insert(event->keycode);
          return;
        }
      }
      if ((capture->capabilities() & 1U) != 0) {
        if (pressed) {
          m_consumedKeycodes.insert(event->keycode);
        } else {
          m_consumedKeycodes.erase(event->keycode);
          m_server->pendingReleases().forgetPress(this, event->keycode);
        }
        if (!m_virtual) {
          capture->captureKey(event->time_msec, m_keyboard, event->keycode, pressed);
        }
        return;
      }
    }
    if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED
        && m_server->selectingRegion()
        && nsyms > 0
        && syms[0] == XKB_KEY_space) {
      m_server->regionSpaceReleased();
    }
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
      if (nsyms > 0 && syms[0] == XKB_KEY_Escape && m_server->cancelWaitingSelection()) {
        cancelRepeat();
        m_server->cancelModifierTap();
        m_consumedKeycodes.insert(event->keycode);
        return;
      }
      if (m_server->selectingRegion()) {
        cancelRepeat();
        m_server->cancelModifierTap();
        m_consumedKeycodes.insert(event->keycode);
        if (freshPress && !modifierOnly && nsyms > 0) {
          if (m_server->handleVtSwitch(syms[0], modifiers)) {
            m_server->keyboards().forgetConsumedKeycodes();
          } else {
            m_server->regionKey(syms[0], modifiers);
          }
        }
        return;
      }
      if (!modifierOnly && nsyms > 0) {
        m_server->cursor()->noteTyping();
      }
      // IME echoes must not cancel the original key's pending tap.
      if (!m_server->inputMethodRelay()->ownsKeyboard(m_keyboard)) {
        m_server->armModifierTap(
            this, event->keycode, std::span<const uint32_t>(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), modifiers
        );
      }
      cancelRepeat();
      bool vtSwitched = false;
      for (int i = 0; i < nsyms; ++i) {
        if (m_server->handleVtSwitch(syms[i], modifiers)) {
          vtSwitched = true;
          handled = true;
        }
      }
      // Modal confirmation consumes non-modifier presses before binds or clients.
      // Enter or a matching press action confirms; release bindings never confirm.
      // Input capture can also offer R to remember approval, and X11 desktop control only accepts Enter or Escape.
      // Modifier-only presses keep held chords intact.
      const bool confirmationConsumed = m_server->permissions().handleKeyPress(
          std::span<const uint32_t>(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0), rawSym, modifiers, modifierOnly,
          freshPress, m_virtual
      );
      handled = handled || confirmationConsumed;
      if (!handled && freshPress && seat->drag != nullptr && nsyms > 0 && syms[0] == XKB_KEY_Escape) {
        // Cancellation can restore keyboard focus synchronously (drag/data_drag_hover_focus).
        m_consumedKeycodes.insert(event->keycode);
        if (m_server->seat()->cancelPointerDrag()) {
          return;
        }
        m_consumedKeycodes.erase(event->keycode);
      }
      // The switcher's navigation wins over desktop shortcuts such as Alt+Escape in a nested session.
      if (Overview* overview = m_server->overview(); !handled
          && overview != nullptr
          && overview->switching()
          && overview->interactive()
          && seat->keyboard_state.focused_surface == nullptr
          && !modifierOnly) {
        for (int i = 0; i < nsyms; ++i) {
          if (syms[i] == XKB_KEY_Tab || syms[i] == XKB_KEY_ISO_Left_Tab) {
            continue;
          }
          m_consumedKeycodes.insert(event->keycode);
          if (overview->handleFallbackKey(syms[i], modifiers)) {
            return;
          }
          m_consumedKeycodes.erase(event->keycode);
        }
      }
      std::optional<Keybind> matched;
      if (!confirmationConsumed) {
        // Snapshot before the press action can change focus, submap, or configuration.
        for (int i = 0; i < nsyms; ++i) {
          const Keybind* release = m_server->matchKeybind(syms[i], rawSym, modifiers, true);
          if (release != nullptr) {
            m_server->pendingReleases().armRelease(this, event->keycode, *release);
            m_consumedKeycodes.insert(event->keycode);
            handled = true;
            break;
          }
        }
        for (int i = 0; i < nsyms; ++i) {
          // The action can move focus, and the enter it sends must already know
          // this press is consumed, or the incoming surface is handed a held key
          // whose release never comes.
          ScopedConsumedKey consumed(m_consumedKeycodes, event->keycode);
          std::optional<Keybind> result = m_server->handleKeybind(syms[i], rawSym, modifiers);
          if (result.has_value()) {
            matched = std::move(result);
            handled = true;
            consumed.keep();
            break;
          }
          if (handled) {
            consumed.keep();
          }
        }
      }
      if (matched.has_value()) {
        armRepeat(*matched, event->keycode);
      }
      // An input-method echo of a key must not activate a second shortcut.
      if (!handled && !m_server->inputMethodRelay()->ownsKeyboard(m_keyboard)) {
        if (GlobalShortcuts* shortcuts = m_server->globalShortcuts()) {
          handled = shortcuts->handlePress(
              this, event->keycode, event->time_msec, std::span(syms, nsyms > 0 ? static_cast<size_t>(nsyms) : 0),
              rawSym, modifiers
          );
        }
      }
      // Unbound plain keys drive overview navigation instead of reaching clients, unless a layer surface (launcher,
      // panel) holds the keyboard: its Escape/arrows belong to it, not to the filmstrip.
      if (!handled && seat->keyboard_state.focused_surface == nullptr) {
        Overview* overview = m_server->overview();
        if (overview != nullptr && overview->interactive() && !m_server->sessionLocked() && !modifierOnly) {
          for (int i = 0; i < nsyms && !handled; ++i) {
            if (!overview->switching() || syms[i] == XKB_KEY_Tab || syms[i] == XKB_KEY_ISO_Left_Tab) {
              handled = overview->handleFallbackKey(syms[i], modifiers);
            }
          }
        }
        // Only an otherwise-unhandled printable press focuses a matching layer surface in the interactive overview.
        // Mark the key consumed across the enter so it is not advertised as held, then let normal delivery forward the
        // press and its later release to the new focus owner.
        if (!handled
            && !modifierOnly
            && overview != nullptr
            && !m_server->inputMethodRelay()->ownsKeyboard(m_keyboard)
            && activeInputMethodGrab() == nullptr) {
          const std::span<const uint32_t> keysyms(syms, static_cast<size_t>(nsyms));
          if (LayerSurface* layer = overview->focusOnTypeTarget(keysyms)) {
            // The enter must describe the keyboard that produced this press, not whichever device last became the
            // seat keyboard.
            wlr_seat_set_keyboard(seat, m_keyboard);
            const ScopedConsumedKey consumed(m_consumedKeycodes, event->keycode);
            layer->focus();
          }
        }
      }
      if (!modifierOnly && m_server->overlays().cheatsheetVisible()) {
        const Keybind* release = m_server->pendingReleases().releaseBind(this, event->keycode);
        if (!(matched && keepsCheatsheet(*matched)) && !(release && keepsCheatsheet(*release))) {
          m_server->overlays().hideCheatsheet();
        }
      }
      if (handled) {
        m_consumedKeycodes.insert(event->keycode);
      }
      if (vtSwitched) {
        // Every release lands on the other VT, so keeping the pressed-key
        // bookkeeping would swallow a later, unrelated release on this one.
        m_server->keyboards().forgetConsumedKeycodes();
      }
    } else if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      if (m_repeatArmed && event->keycode == m_repeatKeycode) {
        cancelRepeat();
      }
      handled = shortcutConsumed || m_consumedKeycodes.contains(event->keycode);
    }

    if (!handled) {
      wlr_input_method_keyboard_grab_v2* grab = activeInputMethodGrab();
      if (grab != nullptr) {
        wlr_input_method_keyboard_grab_v2_set_keyboard(grab, m_keyboard);
        wlr_input_method_keyboard_grab_v2_send_key(grab, event->time_msec, event->keycode, event->state);
      } else {
        // Overview holds the seat, so windows see no keys until it closes. It never hands keyboard focus to a view
        // while open (focusView skips the seat enter), so a non-null focus here is a layer surface that took it
        // deliberately, e.g. a launcher panel; those keep typing.
        const Overview* overview = m_server->overview();
        const bool overviewOwnsKeyboard =
            overview != nullptr && overview->active() && seat->keyboard_state.focused_surface == nullptr;
        if (!overviewOwnsKeyboard) {
          wlr_seat_set_keyboard(seat, m_keyboard);
          wlr_seat_keyboard_notify_key(seat, event->time_msec, event->keycode, event->state);
        }
      }
    }
    // Every release action runs after delivery/consumption, so focus changes cannot strand a held modifier.
    if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
      m_server->executeReleaseBind(this, event->keycode);
      // Keep consumed keys excluded from any focus enter performed by the release action.
      m_consumedKeycodes.erase(event->keycode);
    }
  }

  void Keyboard::handleDestroy() {
    if (m_repeatTimer != nullptr) {
      wl_event_source_remove(m_repeatTimer);
      m_repeatTimer = nullptr;
    }
    wl_list_remove(&m_modifiers.link);
    wl_list_remove(&m_key.link);
    wl_list_remove(&m_destroy.link);
    m_modifiers.link.next = nullptr;
    m_key.link.next = nullptr;
    m_destroy.link.next = nullptr;
    m_server->pendingReleases().forgetSource(this);
    if (GlobalShortcuts* shortcuts = m_server->globalShortcuts()) {
      shortcuts->forgetSource(this);
    }
    Server* server = m_server;
    server->keyboards().remove(this);
    if (Overview* overview = server->overview(); overview != nullptr && overview->switching()) {
      overview->switcherModifiers(server->keyboardModifiers());
    }
  }

  void Keyboard::armRepeat(const Keybind& bind, uint32_t keycode) {
    const int32_t rate = m_keyboard->repeat_info.rate;
    const int32_t delay = m_keyboard->repeat_info.delay;
    const bool repeatable = bind.action != KeybindAction::ScratchpadToggle
        && bind.action != KeybindAction::ScratchpadFocusNext
        && bind.action != KeybindAction::ScratchpadWindowShowNext
        && bind.action != KeybindAction::ScratchpadWindowShowPrevious
        && bind.action != KeybindAction::ScratchpadWindowCycle
        && bind.action != KeybindAction::ScratchpadWindowCyclePrevious;
    if (!bind.repeat || !repeatable || rate <= 0 || delay <= 0) {
      cancelRepeat();
      return;
    }
    m_repeatBind = bind;
    m_repeatKeycode = keycode;
    m_repeatIntervalMs = std::max(1, 1000 / rate);
    if (m_repeatTimer == nullptr) {
      wl_event_loop* loop = wl_display_get_event_loop(m_server->display());
      m_repeatTimer = wl_event_loop_add_timer(loop, onRepeatTimer, this);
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

  int Keyboard::onRepeatTimer(void* data) {
    auto* self = static_cast<Keyboard*>(data);
    if (!self->m_repeatArmed) {
      return 0;
    }
    if (self->m_server->sessionLocked() && !self->m_repeatBind.allowWhenLocked) {
      self->cancelRepeat();
      return 0;
    }
    if (self->m_server->keyboardShortcutsInhibited() && !self->m_repeatBind.allowWhenInhibited) {
      self->cancelRepeat();
      return 0;
    }
    self->m_server->notifyIdleActivity();
    if ((self->m_repeatBind.action == KeybindAction::WindowSwitcherCycle
         || self->m_repeatBind.action == KeybindAction::WindowSwitcherHold)
        && !self->m_server->overview()->switching()) {
      self->cancelRepeat();
      return 0;
    }
    self->m_server->executeAction(self->m_repeatBind);
    wl_event_source_timer_update(self->m_repeatTimer, self->m_repeatIntervalMs);
    return 0;
  }

} // namespace umbriel
