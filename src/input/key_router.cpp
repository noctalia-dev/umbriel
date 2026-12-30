#include "input/key_router.h"

#include "config/keybind.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboards.h"
#include "input/seat.h"
#include "input/shortcut_keysym.h"
#include "overview/overview.h"
#include "scene/screenshot_selection.h"
#include "wlr.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace umbriel {

  namespace {
    // The virtual terminal a chord asks for, 0 for none.
    unsigned requestedVt(xkb_keysym_t keysym, uint32_t modifiers) {
      constexpr uint32_t kChord = WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT;
      if (keysym >= XKB_KEY_XF86Switch_VT_1 && keysym <= XKB_KEY_XF86Switch_VT_12) {
        return 1 + (keysym - XKB_KEY_XF86Switch_VT_1);
      }
      if ((modifiers & kChord) == kChord && keysym >= XKB_KEY_F1 && keysym <= XKB_KEY_F12) {
        return 1 + (keysym - XKB_KEY_F1);
      }
      return 0;
    }

    bool isTab(xkb_keysym_t keysym) { return keysym == XKB_KEY_Tab || keysym == XKB_KEY_ISO_Left_Tab; }
  } // namespace

  KeyRouter::KeyRouter(
      SessionContext session, InputPath path, Keyboards& keyboards, Cursor& cursor, Overview& overview, Hooks hooks
  )
      : m_session(session), m_path(path), m_keyboards(keyboards), m_cursor(cursor), m_overview(overview),
        m_hooks(std::move(hooks)) {}

  void KeyRouter::observeHeldKeys(const Keyboard& keyboard) {
    const wlr_keyboard* device = keyboard.wlr();
    for (size_t index = 0; index < device->num_keycodes; ++index) {
      m_path.shortcuts.observeKey(&keyboard, device->keycodes[index], 0, true);
    }
  }

  void KeyRouter::forget(const Keyboard& keyboard) {
    m_path.bindings.pendingReleases().forgetSource(&keyboard);
    m_path.shortcuts.forgetSource(&keyboard);
  }

  void KeyRouter::modifiersChanged() {
    if (m_session.state.stopping()) {
      return;
    }
    m_overview.switcher().modifiersChanged(m_path.bindings.modifiers());
    if (m_path.selection.selecting()) {
      m_cursor.updateRegionCursor();
    } else {
      m_cursor.refreshInteractiveCursor();
    }
  }

  bool KeyRouter::captureModifiers(Keyboard& keyboard, bool synced) {
    if (!m_path.capture.capturesKeyboard()) {
      return false;
    }
    if (!keyboard.virtualDevice()) {
      if (!synced) {
        m_keyboards.rememberInputSource(keyboard);
      }
      m_path.capture.captureModifiers(keyboard.wlr());
    }
    return true;
  }

  bool KeyRouter::repeat(const Keybind& bind) {
    if (!m_path.bindings.repeatAllowed(bind)) {
      return false;
    }
    m_path.activity.noteContinued();
    if ((bind.action == KeybindAction::WindowSwitcherCycle || bind.action == KeybindAction::WindowSwitcherHold)
        && !m_overview.switching()) {
      return false;
    }
    m_path.bindings.execute(bind);
    return true;
  }

  void KeyRouter::withhold(Keyboard& keyboard, uint32_t keycode, bool pressed) {
    if (pressed) {
      keyboard.consume(keycode);
    } else {
      keyboard.unconsume(keycode);
      m_path.bindings.pendingReleases().forgetPress(&keyboard, keycode);
    }
  }

  // A non-null focus here is a layer surface that took the keyboard deliberately, e.g. a launcher panel: the overview
  // never hands keyboard focus to a view while it is open. Those keep typing.
  bool KeyRouter::overviewHasKeyboard() const {
    return !m_session.state.stopping()
        && m_overview.active()
        && m_session.seat.seat()->keyboard_state.focused_surface == nullptr;
  }

  void KeyRouter::deliver(Keyboard& keyboard, const wlr_keyboard_key_event& event) {
    if (m_keyboards.inputMethodGrab(keyboard) != nullptr || !overviewHasKeyboard()) {
      m_keyboards.deliver(keyboard, event);
    }
  }

  void KeyRouter::route(Keyboard& keyboard, const wlr_keyboard_key_event& event, bool fresh) {
    const bool pressed = event.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    const bool ownedByShortcut = m_path.shortcuts.observeKey(&keyboard, event.keycode, event.time_msec, pressed);
    if (ownedByShortcut && pressed) {
      keyboard.consume(event.keycode);
      return;
    }
    if (pressed && !fresh && m_hooks.swallowsKeyRepeat()) {
      return;
    }
    if (keyboard.virtualDevice() && m_path.capture.capturesKeyboard()) {
      withhold(keyboard, event.keycode, pressed);
      return;
    }
    m_keyboards.rememberInputSource(keyboard);
    if (pressed) {
      m_path.activity.noteStarted();
    } else {
      m_path.activity.noteContinued();
    }
    if (keyboard.virtualDevice() && m_hooks.blocksVirtualKeyboard()) {
      withhold(keyboard, event.keycode, pressed);
      return;
    }

    xkb_state* state = keyboard.wlr()->xkb_state;
    const xkb_keycode_t xkbKeycode = event.keycode + 8;
    const xkb_keysym_t* keysyms = nullptr;
    const int count = xkb_state_key_get_syms(state, xkbKeycode, &keysyms);
    const Press key{
        .keyboard = keyboard,
        .keycode = event.keycode,
        .timeMsec = event.time_msec,
        .keysyms = std::span(keysyms, count > 0 ? static_cast<size_t>(count) : 0),
        .rawKeysym =
            rawShortcutKeysym(xkb_state_get_keymap(state), xkbKeycode, xkb_state_key_get_layout(state, xkbKeycode)),
        // An XF86 key can arrive from a dedicated hotkey device while its modifiers are held on the main keyboard.
        // Match against the combined seat-wide state so those chords behave like keys on one device. A virtual
        // keyboard sends its own modifiers, so it uses only those.
        .modifiers = keyboard.virtualDevice() ? wlr_keyboard_get_modifiers(keyboard.wlr()) : m_keyboards.modifiers(),
        .modifierOnly = count > 0 && keysyms[0] >= XKB_KEY_Shift_L && keysyms[0] <= XKB_KEY_Hyper_R,
        .fresh = fresh,
    };

    if (m_path.capture.active()) {
      keyboard.cancelRepeat();
      if (pressed && pressInCapture(key)) {
        return;
      }
      if (m_path.capture.capturesKeyboard()) {
        withhold(keyboard, event.keycode, pressed);
        m_path.capture.captureKey(keyboard.wlr(), event.keycode, pressed);
        return;
      }
    }

    if (pressed) {
      if (!press(key)) {
        deliver(keyboard, event);
      }
      return;
    }
    if (key.first() == XKB_KEY_space && m_path.selection.selecting()) {
      m_path.selection.spaceReleased();
    }
    keyboard.cancelRepeatOf(event.keycode);
    if (!ownedByShortcut && !keyboard.consumedKeycodes().contains(event.keycode)) {
      deliver(keyboard, event);
    }
    // Every release action runs after delivery/consumption, so focus changes cannot strand a held modifier.
    m_path.bindings.executeRelease(&keyboard, event.keycode);
    // Keep consumed keys excluded from any focus enter performed by the release action.
    keyboard.unconsume(event.keycode);
  }

  bool KeyRouter::switchVt(std::span<const xkb_keysym_t> keysyms, uint32_t modifiers) {
    bool switched = false;
    for (const xkb_keysym_t keysym : keysyms) {
      if (const unsigned vt = requestedVt(keysym, modifiers); vt != 0 && m_hooks.switchVt(vt)) {
        switched = true;
      }
    }
    return switched;
  }

  // Ctrl+Alt+Escape and VT switches stay with the compositor and end capture.
  bool KeyRouter::pressInCapture(const Press& press) {
    if (press.keyboard.virtualDevice()) {
      return false;
    }
    constexpr uint32_t kChord = WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT;
    const bool escape = (press.modifiers & kChord) == kChord
        && std::ranges::contains(press.keysyms, static_cast<xkb_keysym_t>(XKB_KEY_Escape));
    if (!escape && !switchVt(press.keysyms, press.modifiers)) {
      return false;
    }
    m_path.capture.suspend();
    press.keyboard.consume(press.keycode);
    return true;
  }

  bool KeyRouter::pressInSelection(const Press& press) {
    const bool cancelled = press.first() == XKB_KEY_Escape && m_path.selection.cancelWaiting();
    if (!cancelled && !m_path.selection.selecting()) {
      return false;
    }
    press.keyboard.cancelRepeat();
    m_path.bindings.cancelModifierTap();
    press.keyboard.consume(press.keycode);
    if (cancelled || !press.fresh || press.modifierOnly || press.keysyms.empty()) {
      return true;
    }
    if (switchVt(press.keysyms.first(1), press.modifiers)) {
      m_keyboards.forgetConsumedKeycodes();
    } else {
      m_path.selection.key(press.first(), press.modifiers);
    }
    return true;
  }

  bool KeyRouter::cancelDrag(const Press& press) {
    if (!press.fresh || m_session.seat.seat()->drag == nullptr || press.first() != XKB_KEY_Escape) {
      return false;
    }
    // Cancellation can restore keyboard focus synchronously (drag/data_drag_hover_focus).
    press.keyboard.consume(press.keycode);
    if (m_path.seat.cancelPointerDrag()) {
      return true;
    }
    press.keyboard.unconsume(press.keycode);
    return false;
  }

  // The switcher's navigation wins over desktop shortcuts such as Alt+Escape in a nested session.
  bool KeyRouter::pressInSwitcher(const Press& press) {
    if (press.modifierOnly || !m_overview.switching() || !overviewHasKeyboard()) {
      return false;
    }
    for (const xkb_keysym_t keysym : press.keysyms) {
      if (isTab(keysym)) {
        continue;
      }
      press.keyboard.consume(press.keycode);
      if (m_overview.handleFallbackKey(keysym, press.modifiers)) {
        return true;
      }
      press.keyboard.unconsume(press.keycode);
    }
    return false;
  }

  // Unbound plain keys drive overview navigation instead of reaching clients, unless a layer surface (launcher,
  // panel) holds the keyboard: its Escape/arrows belong to it, not to the filmstrip.
  bool KeyRouter::pressInOverview(const Press& press) {
    if (press.modifierOnly || !m_overview.interactive() || m_session.state.hidden() || !overviewHasKeyboard()) {
      return false;
    }
    return std::ranges::any_of(press.keysyms, [&](xkb_keysym_t keysym) {
      return (!m_overview.switching() || isTab(keysym)) && m_overview.handleFallbackKey(keysym, press.modifiers);
    });
  }

  bool KeyRouter::press(const Press& press) {
    if (pressInSelection(press)) {
      return true;
    }
    Keyboard& keyboard = press.keyboard;
    if (!press.modifierOnly && !press.keysyms.empty()) {
      m_cursor.image().noteTyping();
    }
    // An input method's echo of a key must not cancel the original key's pending tap, nor activate a second shortcut.
    const bool mirrored = m_keyboards.mirrored(keyboard);
    Bindings& bindings = m_path.bindings;
    if (!mirrored) {
      bindings.armModifierTap(&keyboard, press.keycode, press.keysyms, press.modifiers);
    }
    keyboard.cancelRepeat();

    const bool vtSwitched = switchVt(press.keysyms, press.modifiers);
    // Modal confirmation consumes non-modifier presses before binds or clients.
    // Enter or a matching press action confirms; release bindings never confirm.
    // Input capture can also offer R to remember approval, and X11 desktop control only accepts Enter or Escape.
    // Modifier-only presses keep held chords intact.
    const bool answered = m_hooks.answerPrompt(press);
    bool handled = vtSwitched || answered;
    if (!handled && (cancelDrag(press) || pressInSwitcher(press))) {
      return true;
    }

    std::optional<Bindings::BoundPress> bound;
    if (!answered) {
      // Snapshot before the press action can change focus, submap, or configuration.
      for (const xkb_keysym_t keysym : press.keysyms) {
        if (const Keybind* release = bindings.matchKey(keysym, press.rawKeysym, press.modifiers, true)) {
          bindings.pendingReleases().armRelease(&keyboard, press.keycode, *release);
          handled = true;
          break;
        }
      }
      // The action can move focus, and the enter it sends must already know
      // this press is consumed, or the incoming surface is handed a held key
      // whose release never comes.
      keyboard.consume(press.keycode);
      for (const xkb_keysym_t keysym : press.keysyms) {
        bound = bindings.handleKey(keysym, press.rawKeysym, press.modifiers);
        if (bound) {
          handled = true;
          break;
        }
      }
      if (!handled) {
        keyboard.unconsume(press.keycode);
      }
    }
    if (bound) {
      keyboard.armRepeat(bound->bind, press.keycode);
    }
    if (!handled && !mirrored) {
      handled = m_path.shortcuts.handlePress(
          &keyboard, press.keycode, press.timeMsec, press.keysyms, press.rawKeysym, press.modifiers
      );
    }
    if (!handled) {
      handled = pressInOverview(press);
    }
    if (!press.modifierOnly && m_hooks.cheatsheetVisible()) {
      const Keybind* release = bindings.pendingReleases().releaseBind(&keyboard, press.keycode);
      const bool kept = (bound && keepsCheatsheet(bound->bind)) || (release != nullptr && keepsCheatsheet(*release));
      if (!kept) {
        m_hooks.hideCheatsheet();
      }
    }
    if (handled) {
      keyboard.consume(press.keycode);
    }
    if (vtSwitched) {
      // Every release lands on the other VT, so keeping the pressed-key
      // bookkeeping would swallow a later, unrelated release on this one.
      m_keyboards.forgetConsumedKeycodes();
    }
    return handled;
  }

} // namespace umbriel
