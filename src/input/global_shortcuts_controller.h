#pragma once

#include "input/global_shortcuts_bridge.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include <xkbcommon/xkbcommon.h>

struct wl_display;

namespace umbriel {

  class Bindings;
  class InputCapture;
  class SessionState;

  // The keys applications register through the portal, which come after the user's own binds.
  class GlobalShortcuts {
  public:
    struct Hooks {
      GlobalShortcutsBridge::AuthorizationRequest authorize;
      GlobalShortcutsBridge::AuthorizationCancelled authorizationCancelled;
      // A prompt is on screen, which gets every key.
      std::function<bool()> promptVisible;
    };

    GlobalShortcuts(const SessionState& state, const InputCapture& capture, const Bindings& bindings);
    ~GlobalShortcuts();

    GlobalShortcuts(const GlobalShortcuts&) = delete;
    GlobalShortcuts& operator=(const GlobalShortcuts&) = delete;

    // Announces the protocol. Until then no application has shortcuts, and only observing and suspending is allowed.
    void start(wl_display* display, Hooks hooks);
    void stop();
    bool running() const { return m_impl != nullptr; }

    bool observeKey(const void* source, uint32_t keycode, uint32_t timeMsec, bool pressed);
    bool handlePress(
        const void* source, uint32_t keycode, uint32_t timeMsec, std::span<const xkb_keysym_t> keysyms,
        xkb_keysym_t rawKeysym, uint32_t modifiers
    );
    void forgetSource(const void* source);
    void suspend();
    void refreshConfig();
    void authorizeSession(GlobalShortcutSessionId id, GlobalShortcutsBridge::Authorization authorization);
    std::optional<std::vector<GlobalShortcutApplication>> inspect() const;
    std::optional<GlobalShortcutEdit>
    prepareEdit(std::string_view application, std::span<const GlobalShortcut> assignments) const;
    [[nodiscard]] bool approveEdit(const GlobalShortcutEdit& edit);
    [[nodiscard]] bool revoke(std::string_view application);

  private:
    struct Impl;

    bool allowed() const;

    const SessionState& m_state;
    const InputCapture& m_capture;
    const Bindings& m_bindings;
    std::unique_ptr<Impl> m_impl;
  };

} // namespace umbriel
