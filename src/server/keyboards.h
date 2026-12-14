#pragma once

#include "input/keyboard_layout.h"
#include "input/surface_layouts.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct wlr_input_device;
struct wlr_keyboard;
struct wlr_surface;
struct xkb_keymap;

namespace umbriel {
  class Keyboard;
  class KeyboardLeds;
  class Server;

  // Owns keyboard devices and everything shared between them: the canonical layout and its synchronization, the
  // keymap cache, lock LEDs, per-surface layout memory, and how keyboard focus reaches a surface.
  class Keyboards {
  public:
    // Construct after the seat and the input method relay exist.
    explicit Keyboards(Server& server);
    ~Keyboards();

    Keyboards(const Keyboards&) = delete;
    Keyboards& operator=(const Keyboards&) = delete;

    void add(wlr_input_device* device);
    void remove(Keyboard* keyboard);
    std::span<const std::unique_ptr<Keyboard>> all() const { return m_keyboards; }
    bool empty() const { return m_keyboards.empty(); }
    bool keyConsumed(wlr_keyboard* keyboard, uint32_t keycode) const;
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

    // The one way keyboard focus reaches a surface. Toplevels, layer-shell
    // surfaces and the lock screen all route through here so that
    // input.keyboard.track_layout sees every focus change. Bypass delivers the
    // enter through an active keyboard grab instead of letting the grab swallow it.
    enum class Grab : uint8_t { Respect, Bypass };
    void notifyEnter(wlr_surface* surface, Grab grab = Grab::Respect);
    void notifyClearFocus();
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

  private:
    void syncLayout(Keyboard* source);
    // Adopt the first keyboard `select` accepts as the session's layout source and follow it.
    template <typename Select> bool selectLayout(Select select);
    void notifyLayoutIpc();

    Server& m_server;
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
  };

} // namespace umbriel
