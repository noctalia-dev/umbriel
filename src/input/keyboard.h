#pragma once

#include "config/config.h"

#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>

struct wlr_input_device;
struct wlr_input_method_keyboard_grab_v2;
struct wlr_keyboard;

namespace umbriel {

  class Server;

  class Keyboard {
  public:
    Keyboard(Server& server, wlr_input_device* device);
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
    // Keycodes whose press a compositor bind consumed, so neither half of the
    // event reaches clients. A focus enter must exclude them: the client never
    // saw the press and will never see the release.
    const std::unordered_set<uint32_t>& consumedKeycodes() const { return m_consumedKeycodes; }
    // Forget consumed keys whose release will never arrive, for example after a
    // VT switch. Otherwise the stale entry swallows a later, unrelated release.
    void forgetConsumedKeycodes() { m_consumedKeycodes.clear(); }
    void prepareInputCapture(bool ending);

  private:
    static void onModifiers(wl_listener* listener, void* data);
    static void onKey(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);

    void handleModifiers();
    void handleKey(void* data);
    void handleDestroy();
    void setLayout(xkb_layout_index_t group);
    // Report a real effective-group transition. Initial setup, config reloads,
    // and compositor-driven synchronization update the tracked index directly.
    void notifyLayoutIfChanged();
    // The input-method grab for this keyboard, or null when none applies. Always null while locked, so an IME cannot
    // keylog the lock screen.
    wlr_input_method_keyboard_grab_v2* activeInputMethodGrab() const;
    void armRepeat(const Keybind& bind, uint32_t keycode);
    void cancelRepeat();
    static int onRepeatTimer(void* data);

    Server* m_server = nullptr;
    wlr_keyboard* m_keyboard = nullptr;
    bool m_virtual = false;
    std::string m_deviceName;
    bool m_syncingLayout = false;
    xkb_layout_index_t m_lastNotifiedLayout = XKB_LAYOUT_INVALID;
    const xkb_keymap* m_shortcutKeymap = nullptr;
    std::vector<uint8_t> m_layoutHasAsciiLetters;
    xkb_layout_index_t m_shortcutReferenceLayout = XKB_LAYOUT_INVALID;

    wl_listener m_modifiers{};
    wl_listener m_key{};
    wl_listener m_destroy{};

    wl_event_source* m_repeatTimer = nullptr;
    Keybind m_repeatBind{};
    uint32_t m_repeatKeycode = 0;
    int m_repeatIntervalMs = 0;
    bool m_repeatArmed = false;
    // Keycodes whose press a keybind consumed, so the release is withheld from the focused client too.
    std::unordered_set<uint32_t> m_consumedKeycodes;
    std::unordered_set<uint32_t> m_pressedKeycodes;
  };

} // namespace umbriel
