#pragma once

#include "core/seat_focus.h"
#include "core/session_context.h"
#include "input/input_path.h"
#include "input/keyboard_layout.h"
#include "input/surface_layouts.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;
struct wlr_input_method_keyboard_grab_v2;
struct wlr_keyboard;
struct wlr_keyboard_key_event;
struct wlr_surface;
struct xkb_keymap;

namespace umbriel {
#if UMBRIEL_HAS_XWAYLAND
  class EisInput;
#endif
  class InputMethodRelay;
  class KeyRouter;
  class Keyboard;
  class KeyboardLeds;

  // Owns keyboard devices and everything shared between them: the canonical layout and its synchronization, the
  // keymap cache, lock LEDs, per-surface layout memory, how keyboard focus reaches a surface, and where a key that no
  // part of the compositor took is delivered: the input method that grabbed the keyboard, or the focused client.
  class Keyboards {
  public:
    struct Hooks {
#if UMBRIEL_HAS_XWAYLAND
      // Keyboard focus moved from an X11 window to a Wayland one.
      std::function<void()> leftXwayland;
#endif
      // A keyboard arrived or left.
      std::function<void()> countChanged;
    };

    // Construct after the seat exists. Also accepts the keyboards that clients create.
    Keyboards(
        SessionContext session, InputPath path, InputMethodRelay& inputMethod,
#if UMBRIEL_HAS_XWAYLAND
        EisInput& emulation,
#endif
        KeyRouter& router, Hooks hooks
    );
    ~Keyboards();

    Keyboards(const Keyboards&) = delete;
    Keyboards& operator=(const Keyboards&) = delete;

    void add(wlr_input_device* device);
    void remove(Keyboard* keyboard);
    std::span<const std::unique_ptr<Keyboard>> all() const { return m_keyboards; }
    wl_event_loop* eventLoop() const;
    bool empty() const { return m_keyboards.empty(); }
    // The modifiers held on every keyboard together. Leaves out the one an input method mirrors events on: those
    // already ran through shortcut matching, and its last mask can outlive the grab and turn a later plain key into a
    // chord.
    uint32_t modifiers() const;
    // An input capture has the keyboards.
    bool captured() const;
    // An input capture took the keyboards from local clients, or gave them back. Focus is the caller's to restore.
    void setCaptured(bool captured);
    // Whether an input method mirrors events on this keyboard.
    bool mirrored(const Keyboard& keyboard) const;
    // Tells the key router about keys that were down before it could see them.
    void reportHeldKeys();
    // Whether any keyboard holds a key that types `sym`, leaving out the one an input method mirrors events on.
    bool holdsKeysym(uint32_t sym) const;
    bool keyConsumed(const wlr_keyboard* keyboard, uint32_t keycode) const;
    void applyConfig();

    bool cycleLayout();
    bool setLayout(std::string_view layout);
    // Select a layout by its position in the keyboard's keymap: 1-based, or from the end when
    // negative. False when no physical keyboard has that group.
    bool setLayoutByIndex(int index);
    // A physical keyboard changed groups through real input. It becomes the
    // canonical source for IPC state and compatible keyboard synchronization.
    void layoutChanged(Keyboard* origin);
    struct LayoutState {
      std::vector<std::string> names;
      uint32_t currentIndex = 0;
    };
    // The canonical physical keyboard's layout vocabulary and effective group.
    // Nullopt when no configured physical keyboard exists.
    std::optional<LayoutState> layoutState() const;
    // The keyboard whose layout the others follow, or nullptr before any keyboard reported one.
    wlr_keyboard* layoutSource() const;

    // Behind SeatFocus: gives the keyboard to `surface` with its remembered layout, or takes it from every surface.
    void enterFocus(wlr_surface* surface, SeatFocus::Grab grab);
    void clearFocus();
    // Drop every keyboard's consumed-press bookkeeping, for transitions that
    // eat the matching releases.
    void forgetConsumedKeycodes();

    // systemd-localed's keymap, for keyboards whose config sets no XKB names. Empty when unused or unavailable.
    const XkbNames& systemKeymap() const { return m_systemKeymap; }
    // Re-reads the systemd-localed keymap; true when it changed.
    bool refreshSystemKeymap();
    // The keymap compiled from `names`, shared by every keyboard that resolves to the same names: a desk's keyboard
    // devices (consumer control, system control, mouse-with-keys nodes) otherwise each compile and keep a copy. Returns
    // a new reference the caller unrefs, or null when the names do not compile.
    xkb_keymap* compileKeymap(const XkbNames& names);

    void rememberInputSource(Keyboard& keyboard);
    void refreshLeds();
    bool syncingLocks() const;
    // Lets clients and emulated keyboards follow a keyboard whose layout the compositor changed.
    void layoutSynced(Keyboard& keyboard);
    // The user pressed, released or locked a modifier.
    void modifiersChanged(Keyboard& keyboard);
    // Hands a key to the input method or the focused client.
    void deliver(Keyboard& keyboard, const wlr_keyboard_key_event& event);
    // The input method's grab for this keyboard, or null when none applies. Always null while locked, so an IME cannot
    // keylog the lock screen.
    wlr_input_method_keyboard_grab_v2* inputMethodGrab(const Keyboard& keyboard) const;

  private:
    // A virtual keyboard whose client has not sent a keymap yet.
    struct PendingKeyboard;

    static void onNewVirtualKeyboard(wl_listener* listener, void* data);
    void forgetPending(const PendingKeyboard* pending);
    void syncLayout(Keyboard* source);
    // Adopt the first keyboard `select` accepts as the session's layout source and follow it.
    template <typename Select> bool selectLayout(Select select);
    void notifyLayoutIpc();

    SessionContext m_session;
    InputPath m_path;
    InputMethodRelay& m_inputMethod;
#if UMBRIEL_HAS_XWAYLAND
    EisInput& m_emulation;
#endif
    KeyRouter& m_router;
    Hooks m_hooks;
    std::vector<std::unique_ptr<Keyboard>> m_keyboards;
    std::unique_ptr<KeyboardLeds> m_leds;
    SurfaceLayoutMemory m_surfaceLayouts;
    XkbNames m_systemKeymap;
    // Last keymap compileKeymap built and the names it came from. applyConfig drops it so a reload reads the XKB files
    // again.
    XkbNames m_compiledKeymapNames;
    xkb_keymap* m_compiledKeymap = nullptr;
    Keyboard* m_layoutSource = nullptr;
    Keyboard* m_inputSource = nullptr;
    std::vector<std::unique_ptr<PendingKeyboard>> m_pending;
    wl_listener m_newVirtualKeyboard{};
  };

} // namespace umbriel
