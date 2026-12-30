#pragma once

#include "config/keybind.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>

struct wlr_input_device;
struct wlr_input_method_keyboard_grab_v2;
struct wlr_keyboard;
struct wlr_keyboard_key_event;

namespace umbriel {

  class KeyRouter;
  class Keyboards;

  // One keyboard device: its keymap and layout, the keys down on it, and the bind it repeats.
  class Keyboard {
  public:
    Keyboard(Keyboards& owner, KeyRouter& router, wlr_input_device* device);
    ~Keyboard();

    Keyboard(const Keyboard&) = delete;
    Keyboard& operator=(const Keyboard&) = delete;

    wlr_keyboard* wlr() const { return m_keyboard; }
    bool holdsKeysym(xkb_keysym_t sym) const;
    // Virtual keyboards own their keymap and groups; compositor configuration
    // and layout synchronization must not replace or rotate them.
    bool virtualDevice() const { return m_virtual; }
    void applyConfig();
    // Lock the next XKB group, wrapping at the end. False when this physical
    // keyboard has fewer than two layouts.
    bool cycleLayout();
    // Adopt the source keyboard's effective layout when this keymap contains
    // the same named layout, without selecting this keyboard on the seat.
    void syncLayoutFrom(const Keyboard& source);
    // Select a named layout on this physical keyboard without making it the
    // seat's active input device. False when the keymap lacks that layout.
    bool setLayoutByName(std::string_view name);
    // Select a layout by its position in this keymap: 1-based, or from the end when negative.
    // False when this physical keyboard has no such group.
    bool setLayoutByIndex(int index);

    // Keycodes whose press the compositor consumed, so neither half of the
    // event reaches clients. A focus enter must exclude them: the client never
    // saw the press and will never see the release.
    const std::unordered_set<uint32_t>& consumedKeycodes() const { return m_consumedKeycodes; }
    void consume(uint32_t keycode) { m_consumedKeycodes.insert(keycode); }
    void unconsume(uint32_t keycode) { m_consumedKeycodes.erase(keycode); }
    void consumeHeldKeys();
    // Forget consumed keys whose release will never arrive, for example after a
    // VT switch. Otherwise the stale entry swallows a later, unrelated release.
    void forgetConsumedKeycodes() { m_consumedKeycodes.clear(); }
    // Lets go of every key the input method was given, when it will not see the releases.
    void releaseHeldKeysTo(wlr_input_method_keyboard_grab_v2& grab) const;

    // Runs `bind` again at the keyboard's repeat rate until the key is released, if it is one that repeats.
    void armRepeat(const Keybind& bind, uint32_t keycode);
    void cancelRepeat();
    void cancelRepeatOf(uint32_t keycode);

  private:
    static void onModifiers(wl_listener* listener, void* data);
    static void onKey(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static int onRepeatTimer(void* data);

    void handleModifiers();
    void handleKey(const wlr_keyboard_key_event& event);
    void setLayout(xkb_layout_index_t group);
    // Report a real effective-group transition. Initial setup, config reloads,
    // and compositor-driven synchronization update the tracked index directly.
    void notifyLayoutIfChanged();

    Keyboards& m_owner;
    KeyRouter& m_router;
    wlr_keyboard* m_keyboard;
    bool m_virtual;
    std::string m_deviceName;
    bool m_syncingLayout = false;
    xkb_layout_index_t m_lastNotifiedLayout = XKB_LAYOUT_INVALID;

    wl_listener m_modifiers{};
    wl_listener m_key{};
    wl_listener m_destroy{};

    wl_event_source* m_repeatTimer = nullptr;
    Keybind m_repeatBind{};
    uint32_t m_repeatKeycode = 0;
    int m_repeatIntervalMs = 0;
    bool m_repeatArmed = false;
    std::unordered_set<uint32_t> m_consumedKeycodes;
    std::unordered_set<uint32_t> m_pressedKeycodes;
  };

} // namespace umbriel
