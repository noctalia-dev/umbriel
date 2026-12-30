#pragma once

#include "core/session_context.h"
#include "input/input_path.h"

#include <cstdint>
#include <functional>
#include <span>
#include <xkbcommon/xkbcommon.h>

struct wlr_keyboard_key_event;

namespace umbriel {

  class Cursor;
  class Keyboard;
  class Keyboards;
  class Overview;
  struct Keybind;

  // Decides who gets a key: an input capture, a screenshot selection, a prompt, a bind, a shortcut an application
  // registered, the overview, or the client that has the keyboard.
  class KeyRouter {
  public:
    // A key going down, with everything it can be matched by.
    struct Press {
      Keyboard& keyboard;
      uint32_t keycode = 0;
      uint32_t timeMsec = 0;
      std::span<const xkb_keysym_t> keysyms;
      xkb_keysym_t rawKeysym = 0;
      uint32_t modifiers = 0;
      bool modifierOnly = false;
      // False when the device repeats a key that is already down.
      bool fresh = false;

      xkb_keysym_t first() const { return keysyms.empty() ? XKB_KEY_NoSymbol : keysyms.front(); }
    };

    struct Hooks {
      // A prompt on screen takes the press as its answer. Returns whether it was consumed.
      std::function<bool(const Press&)> answerPrompt;
      // A prompt is up that repeated presses must not reach, nor anything behind it.
      std::function<bool()> swallowsKeyRepeat;
      // A prompt is up that virtual keyboards must not be able to answer.
      std::function<bool()> blocksVirtualKeyboard;
      std::function<bool()> cheatsheetVisible;
      std::function<void()> hideCheatsheet;
      // Leaves for another virtual terminal, ending application shortcuts and captures first. False without a session
      // that can.
      std::function<bool(unsigned vt)> switchVt;
    };

    KeyRouter(
        SessionContext session, InputPath path, Keyboards& keyboards, Cursor& cursor, Overview& overview, Hooks hooks
    );

    KeyRouter(const KeyRouter&) = delete;
    KeyRouter& operator=(const KeyRouter&) = delete;

    void route(Keyboard& keyboard, const wlr_keyboard_key_event& event, bool fresh);
    // Runs a held bind again. False when it must stop repeating.
    bool repeat(const Keybind& bind);
    // Hands a modifier change to the input capture that has the keyboards, if one does. `synced` tells a change the
    // compositor made from one the user made.
    bool captureModifiers(Keyboard& keyboard, bool synced);
    // The modifiers held on any keyboard changed.
    void modifiersChanged();
    // Application shortcuts tell a press from a key that was already down.
    void observeHeldKeys(const Keyboard& keyboard);
    // The keyboard goes away with whatever is still held on it.
    void forget(const Keyboard& keyboard);

  private:
    // Each returns whether the press ends there.
    bool press(const Press& press);
    bool pressInSelection(const Press& press);
    bool cancelDrag(const Press& press);
    bool pressInSwitcher(const Press& press);
    bool pressInOverview(const Press& press);
    bool switchVt(std::span<const xkb_keysym_t> keysyms, uint32_t modifiers);

    bool pressInCapture(const Press& press);
    // Keeps a key from every client without acting on it.
    void withhold(Keyboard& keyboard, uint32_t keycode, bool pressed);
    // Hands a key nobody took to the input method or the focused client, unless the overview holds the seat.
    void deliver(Keyboard& keyboard, const wlr_keyboard_key_event& event);
    // Windows see no keys until the overview closes.
    bool overviewHasKeyboard() const;

    SessionContext m_session;
    InputPath m_path;
    Keyboards& m_keyboards;
    Cursor& m_cursor;
    Overview& m_overview;
    Hooks m_hooks;
  };

} // namespace umbriel
