#include "core/log.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/seat.h"
#include "input/system_keymap.h"
#include "input/text_input.h"
#include "output/output.h"
#include "server/ipc.h"
#include "server/pointer_devices.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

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

  void Server::addEmulatedKeyboard(wlr_input_device* device) {
    addKeyboard(device);
    updateSeatCapabilities();
  }

  void Server::addEmulatedPointer(wlr_input_device* device) { m_pointers->add(device); }

  wlr_keyboard* Server::layoutSourceKeyboard() const {
    return m_keyboardLayoutSource != nullptr ? m_keyboardLayoutSource->wlr() : nullptr;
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

} // namespace umbriel
