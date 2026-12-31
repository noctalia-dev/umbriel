#include "input/keyboards.h"

#include "config/config.h"
#include "core/log.h"
#include "core/session_state.h"
#include "core/state_events.h"
#if UMBRIEL_HAS_XWAYLAND
#include "input/eis.h"
#endif
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "input/key_router.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <unordered_set>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("keyboard");
  } // namespace

  struct Keyboards::PendingKeyboard {
    Keyboards& owner;
    wlr_keyboard* keyboard;
    wl_listener keymap{};
    wl_listener destroy{};

    PendingKeyboard(Keyboards& owner, wlr_keyboard* keyboard) : owner(owner), keyboard(keyboard) {
      keymap.notify = [](wl_listener* listener, void*) {
        PendingKeyboard* self;
        self = wl_container_of(listener, self, keymap);
        if (self->keyboard->keymap != nullptr) {
          Keyboards& keyboards = self->owner;
          wlr_input_device* device = &self->keyboard->base;
          keyboards.forgetPending(self);
          keyboards.add(device);
        }
      };
      wl_signal_add(&keyboard->events.keymap, &keymap);
      destroy.notify = [](wl_listener* listener, void*) {
        PendingKeyboard* self;
        self = wl_container_of(listener, self, destroy);
        self->owner.forgetPending(self);
      };
      wl_signal_add(&keyboard->base.events.destroy, &destroy);
    }
    ~PendingKeyboard() {
      wl_list_remove(&keymap.link);
      wl_list_remove(&destroy.link);
    }

    PendingKeyboard(const PendingKeyboard&) = delete;
    PendingKeyboard& operator=(const PendingKeyboard&) = delete;
  };

  Keyboards::Keyboards(
      SessionContext session, InputPath path, InputMethodRelay& inputMethod,
#if UMBRIEL_HAS_XWAYLAND
      EisInput& emulation,
#endif
      KeyRouter& router, Hooks hooks
  )
      : m_session(session), m_path(path), m_inputMethod(inputMethod),
#if UMBRIEL_HAS_XWAYLAND
        m_emulation(emulation),
#endif
        m_router(router), m_hooks(std::move(hooks)),
        m_leds(std::make_unique<KeyboardLeds>(eventLoop(), [this](wlr_keyboard* keyboard) {
          return !m_inputMethod.ownsKeyboard(keyboard);
        })) {
    wlr_virtual_keyboard_manager_v1* manager = wlr_virtual_keyboard_manager_v1_create(session.seat.seat()->display);
    m_newVirtualKeyboard.notify = onNewVirtualKeyboard;
    wl_signal_add(&manager->events.new_virtual_keyboard, &m_newVirtualKeyboard);
  }

  Keyboards::~Keyboards() {
    wl_list_remove(&m_newVirtualKeyboard.link);
    m_pending.clear();
    m_keyboards.clear();
    m_leds.reset();
    xkb_keymap_unref(m_compiledKeymap);
  }

  wl_event_loop* Keyboards::eventLoop() const { return wl_display_get_event_loop(m_session.seat.seat()->display); }

  void Keyboards::onNewVirtualKeyboard(wl_listener* listener, void* data) {
    Keyboards* self;
    self = wl_container_of(listener, self, m_newVirtualKeyboard);
    wlr_keyboard* keyboard = &static_cast<wlr_virtual_keyboard_v1*>(data)->keyboard;
    if (keyboard->keymap != nullptr) {
      self->add(&keyboard->base);
      return;
    }
    // Virtual-keyboard creation and keymap upload are separate protocol
    // requests. Do not expose the device until it has a usable map, otherwise
    // wlroots broadcasts a transient no-keymap event to every keyboard client.
    self->m_pending.push_back(std::make_unique<PendingKeyboard>(*self, keyboard));
  }

  void Keyboards::forgetPending(const PendingKeyboard* pending) {
    std::erase_if(m_pending, [pending](const auto& entry) { return entry.get() == pending; });
  }

  bool Keyboards::keyConsumed(const wlr_keyboard* keyboard, uint32_t keycode) const {
    const auto entry =
        std::ranges::find_if(m_keyboards, [keyboard](const auto& candidate) { return candidate->wlr() == keyboard; });
    return entry != m_keyboards.end() && (*entry)->consumedKeycodes().contains(keycode);
  }

  bool Keyboards::mirrored(const Keyboard& keyboard) const { return m_inputMethod.ownsKeyboard(keyboard.wlr()); }

  bool Keyboards::captured() const { return m_path.capture.capturesKeyboard(); }

  uint32_t Keyboards::modifiers() const {
    uint32_t modifiers = 0;
    for (const auto& keyboard : m_keyboards) {
      if (!mirrored(*keyboard)) {
        modifiers |= wlr_keyboard_get_modifiers(keyboard->wlr());
      }
    }
    return modifiers;
  }

  void Keyboards::reportHeldKeys() {
    for (const auto& keyboard : m_keyboards) {
      m_router.observeHeldKeys(*keyboard);
    }
  }

  wlr_keyboard* Keyboards::layoutSource() const { return m_layoutSource != nullptr ? m_layoutSource->wlr() : nullptr; }

  void Keyboards::add(wlr_input_device* device) {
    wlr_seat* seat = m_session.seat.seat();
    const bool seatHasKeyboard = wlr_seat_get_keyboard(seat) != nullptr;
    // An input method can hand its grabbed keymap back on its own keyboard.
    m_inputMethod.canonicalizeOwnedKeyboardKeymap(wlr_keyboard_from_input_device(device));
    auto entry = std::make_unique<Keyboard>(*this, m_router, device);
    Keyboard* keyboard = entry.get();
    m_keyboards.push_back(std::move(entry));

    if (!keyboard->virtualDevice()) {
      if (m_layoutSource == nullptr) {
        m_layoutSource = keyboard;
      } else {
        keyboard->syncLayoutFrom(*m_layoutSource);
      }
      notifyLayoutIpc();
    }

    // Pending virtual keyboards are promoted only after their first keymap.
    // Keep the same guard for physical-keymap setup failures so wlroots never
    // broadcasts a transient no-keymap event from this path.
    if (!seatHasKeyboard && keyboard->wlr()->keymap != nullptr) {
      wlr_seat_set_keyboard(seat, keyboard->wlr());
    }
    m_leds->add(keyboard->wlr(), keyboard->virtualDevice(), config().input.keyboard.numlockToggle);
    m_router.observeHeldKeys(*keyboard);
    if (!keyboard->virtualDevice()) {
      m_path.capture.addKeyboard(keyboard->wlr());
    }
    m_hooks.countChanged();
  }

  bool Keyboards::cycleLayout() {
    if (m_layoutSource != nullptr && m_layoutSource->cycleLayout()) {
      return true;
    }
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != m_layoutSource && keyboard->cycleLayout()) {
        return true;
      }
    }
    return false;
  }

  void Keyboards::syncLayout(Keyboard* source) {
    for (const auto& keyboard : m_keyboards) {
      if (keyboard.get() != source) {
        keyboard->syncLayoutFrom(*source);
      }
    }
  }

  void Keyboards::layoutChanged(Keyboard* origin) {
    m_layoutSource = origin;
    syncLayout(origin);
    notifyLayoutIpc();
  }

  std::optional<Keyboards::LayoutState> Keyboards::layoutState() const {
    const Keyboard* source = m_layoutSource;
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
    LayoutState state;
    const xkb_layout_index_t count = xkb_keymap_num_layouts(wlrKeyboard->keymap);
    state.names.reserve(count);
    for (xkb_layout_index_t i = 0; i < count; ++i) {
      const char* name = xkb_keymap_layout_get_name(wlrKeyboard->keymap, i);
      state.names.emplace_back(name != nullptr ? name : "");
    }
    state.currentIndex = xkb_state_serialize_layout(wlrKeyboard->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    return state;
  }

  void Keyboards::notifyLayoutIpc() { m_session.events.changed(StateEvent::KeyboardLayout); }

  template <typename Select> bool Keyboards::selectLayout(Select select) {
    Keyboard* source = nullptr;
    if (m_layoutSource != nullptr && select(m_layoutSource)) {
      source = m_layoutSource;
    } else {
      for (const auto& keyboard : m_keyboards) {
        if (keyboard.get() != m_layoutSource && select(keyboard.get())) {
          source = keyboard.get();
          break;
        }
      }
    }
    if (source == nullptr) {
      return false;
    }
    m_layoutSource = source;
    syncLayout(source);
    notifyLayoutIpc();
    return true;
  }

  bool Keyboards::setLayout(std::string_view layout) {
    return !layout.empty() && selectLayout([layout](Keyboard* keyboard) { return keyboard->setLayoutByName(layout); });
  }

  bool Keyboards::setLayoutByIndex(int index) {
    return selectLayout([index](Keyboard* keyboard) { return keyboard->setLayoutByIndex(index); });
  }

  void Keyboards::enterFocus(wlr_surface* surface, SeatFocus::Grab grab) {
    if (captured()) {
      return;
    }
    wlr_seat* seat = m_session.seat.seat();
    wlr_surface* previous = seat->keyboard_state.focused_surface;
#if UMBRIEL_HAS_XWAYLAND
    const bool leavesXwayland = previous != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(previous) != nullptr
        && surface != nullptr
        && wlr_xwayland_surface_try_from_wlr_surface(surface) == nullptr;
#endif

    if (config().input.keyboard.trackLayout == TrackLayout::Window) {
      if (const auto state = layoutState();
          state.has_value() && state->currentIndex < state->names.size() && !state->names.empty()) {
        const std::string_view current = state->names[state->currentIndex];
        if (!current.empty()) {
          // Panels and their popups borrow focus without owning a window layout.
          if (LayerSurface::fromSurface(previous) == nullptr) {
            m_surfaceLayouts.remember(previous, current);
          }
          if (surface != nullptr && LayerSurface::fromSurface(surface) == nullptr) {
            const std::optional<std::string_view> recalled = m_surfaceLayouts.recall(surface);
            const std::string_view target = recalled.value_or(state->names.front());
            if (!target.empty() && target != current) {
              // Drop focus before changing the group so the outgoing client
              // cannot receive the incoming surface's modifier state.
              wlr_seat_keyboard_notify_clear_focus(seat);
              if (!setLayout(target) && recalled.has_value()) {
                m_surfaceLayouts.forget(surface);
                setLayout(state->names.front());
              }
            }
          }
        }
      }
    }

    // An active grab's enter handler decides where focus goes; an xdg_popup grab ignores it entirely.
    const auto enter = [&](wlr_surface* target, const uint32_t* keycodes, size_t count,
                           const wlr_keyboard_modifiers* modifiers) {
      if (grab == SeatFocus::Grab::Bypass) {
        wlr_seat_keyboard_enter(seat, target, keycodes, count, modifiers);
      } else {
        wlr_seat_keyboard_notify_enter(seat, target, keycodes, count, modifiers);
      }
#if UMBRIEL_HAS_XWAYLAND
      if (leavesXwayland) {
        m_hooks.leftXwayland();
      }
#endif
    };

    wlr_keyboard* keyboard = wlr_seat_get_keyboard(seat);
    if (keyboard == nullptr) {
      enter(surface, nullptr, 0, nullptr);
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
  }

  void Keyboards::forgetConsumedKeycodes() {
    for (const std::unique_ptr<Keyboard>& entry : m_keyboards) {
      entry->forgetConsumedKeycodes();
    }
  }

  void Keyboards::clearFocus() {
    wlr_seat* seat = m_session.seat.seat();
    // Remember what the outgoing surface was using, but leave the active layout
    // alone because no incoming surface has a layout to restore.
    auto* previous = seat->keyboard_state.focused_surface;
    if (config().input.keyboard.trackLayout == TrackLayout::Window && LayerSurface::fromSurface(previous) == nullptr) {
      if (const auto state = layoutState(); state.has_value() && state->currentIndex < state->names.size()) {
        m_surfaceLayouts.remember(previous, state->names[state->currentIndex]);
      }
    }
    wlr_seat_keyboard_notify_clear_focus(seat);
  }

  bool Keyboards::holdsKeysym(uint32_t sym) const {
    return std::ranges::any_of(m_keyboards, [&](const auto& keyboard) {
      return !mirrored(*keyboard) && keyboard->holdsKeysym(sym);
    });
  }

  void Keyboards::rememberInputSource(Keyboard& keyboard) {
    if (!mirrored(keyboard)) {
      m_inputSource = &keyboard;
    }
    if (!m_session.state.stopping()) {
      m_leds->update(keyboard.wlr());
    }
  }

  bool Keyboards::syncingLocks() const { return m_leds->syncing(); }

  wlr_input_method_keyboard_grab_v2* Keyboards::inputMethodGrab(const Keyboard& keyboard) const {
    return m_session.state.hidden() ? nullptr : m_inputMethod.grabForKeyboard(keyboard.wlr());
  }

  void Keyboards::setCaptured(bool captured) {
    for (const auto& keyboard : m_keyboards) {
      keyboard->cancelRepeat();
      if (!captured) {
        // What is still held was pressed for the capturing client. Its releases must not reach a local one.
        keyboard->consumeHeldKeys();
      } else if (wlr_input_method_keyboard_grab_v2* grab = inputMethodGrab(*keyboard)) {
        keyboard->releaseHeldKeysTo(*grab);
      }
    }
    if (captured) {
      m_session.seat.clear();
      m_path.seat.notifyPointerModifiers(true);
    }
  }

  void Keyboards::layoutSynced(Keyboard& keyboard) {
    refreshLeds();
    // A config reload can remap the seat's current keyboard to a differently
    // ordered matching group. Forward that current state, but never select or
    // forward a sibling keyboard merely because it was synchronized.
    wlr_seat* seat = m_session.seat.seat();
    if (wlr_seat_get_keyboard(seat) != keyboard.wlr()) {
      return;
    }
    if (wlr_input_method_keyboard_grab_v2* grab = inputMethodGrab(keyboard)) {
      wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard.wlr());
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &keyboard.wlr()->modifiers);
    } else {
      wlr_seat_keyboard_notify_modifiers(seat, &keyboard.wlr()->modifiers);
    }
    m_path.seat.notifyPointerModifiers();
  }

  void Keyboards::modifiersChanged(Keyboard& keyboard) {
#if UMBRIEL_HAS_XWAYLAND
    if (!keyboard.virtualDevice()) {
      m_emulation.updateModifiers(keyboard.wlr()->modifiers);
    }
#endif
    rememberInputSource(keyboard);
    keyboard.cancelRepeat();
    m_path.activity.noteContinued();
    wlr_seat* seat = m_session.seat.seat();
    if (wlr_input_method_keyboard_grab_v2* grab = inputMethodGrab(keyboard)) {
      wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard.wlr());
      wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &keyboard.wlr()->modifiers);
    } else {
      wlr_seat_set_keyboard(seat, keyboard.wlr());
      wlr_seat_keyboard_notify_modifiers(seat, &keyboard.wlr()->modifiers);
    }
    // A grabbed keyboard may differ from the seat keyboard. Only forward
    // masks belonging to the keymap already sent to pointer clients.
    if (wlr_seat_get_keyboard(seat) == keyboard.wlr()) {
      m_path.seat.notifyPointerModifiers();
    }
  }

  void Keyboards::deliver(Keyboard& keyboard, const wlr_keyboard_key_event& event) {
    if (wlr_input_method_keyboard_grab_v2* grab = inputMethodGrab(keyboard)) {
      wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard.wlr());
      wlr_input_method_keyboard_grab_v2_send_key(grab, event.time_msec, event.keycode, event.state);
      return;
    }
    wlr_seat* seat = m_session.seat.seat();
    wlr_seat_set_keyboard(seat, keyboard.wlr());
    wlr_seat_keyboard_notify_key(seat, event.time_msec, event.keycode, event.state);
  }

  void Keyboards::refreshLeds() {
    if (!m_session.state.stopping()) {
      m_leds->update();
    }
  }

  void Keyboards::remove(Keyboard* keyboard) {
    m_path.capture.removeKeyboard(keyboard->wlr());
    wlr_seat* seat = m_session.seat.seat();
    const bool seatKeyboardRemoved = wlr_seat_get_keyboard(seat) == keyboard->wlr();
    const bool sourceRemoved = m_layoutSource == keyboard;
    if (m_inputSource == keyboard) {
      m_inputSource = nullptr;
    }
    m_leds->remove(keyboard->wlr());
    std::erase_if(m_keyboards, [keyboard](const std::unique_ptr<Keyboard>& entry) { return entry.get() == keyboard; });
    if (seatKeyboardRemoved) {
      wlr_keyboard* replacement = m_inputSource != nullptr ? m_inputSource->wlr() : nullptr;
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
      m_path.seat.notifyPointerModifiers(replacement == nullptr);
    }
    if (sourceRemoved) {
      m_layoutSource = nullptr;
      for (const auto& entry : m_keyboards) {
        if (!entry->virtualDevice()) {
          m_layoutSource = entry.get();
          break;
        }
      }
      notifyLayoutIpc();
    }
    m_hooks.countChanged();
    m_router.modifiersChanged();
  }

  void Keyboards::applyConfig() {
    xkb_keymap_unref(m_compiledKeymap);
    m_compiledKeymap = nullptr;
    m_surfaceLayouts.clear();
    for (const auto& keyboard : m_keyboards) {
      keyboard->applyConfig();
      if (!keyboard->virtualDevice()) {
        m_path.capture.updateKeymap(keyboard->wlr());
      }
      // A rebuilt keymap can gain locks absent from its predecessor. Reapply
      // shared state after the per-device restoration has finished.
      refreshLeds();
    }
#if UMBRIEL_HAS_XWAYLAND
    m_emulation.applyConfig();
#endif
    if (m_layoutSource != nullptr) {
      syncLayout(m_layoutSource);
      notifyLayoutIpc();
    }
  }

  xkb_keymap* Keyboards::compileKeymap(const XkbNames& names) {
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

  bool Keyboards::refreshSystemKeymap() {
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

} // namespace umbriel
