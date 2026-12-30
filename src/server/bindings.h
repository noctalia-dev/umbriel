#pragma once

#include "input/pending_releases.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace umbriel {
  class Server;
  enum class WheelDirection;
  struct Keybind;

  // Matches keys, buttons and wheel steps to binds, and is the one place an action runs from, whatever asked for it.
  class Bindings {
  public:
    explicit Bindings(Server& server) : m_server(server) {}

    Bindings(const Bindings&) = delete;
    Bindings& operator=(const Bindings&) = delete;

    // Runs a parsed action, whether a keybind, hot corner, hot edge, overview shortcut, or IPC request triggered it.
    // Returns whether it was consumed. A failure to report goes to `error`.
    bool execute(const Keybind& bind, std::string* error = nullptr, bool* cooldownBlocked = nullptr);

    // Drops state that refers to binds the configuration no longer has.
    void reload();

    std::optional<Keybind> handleKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers);
    // Null when no bind matched or its action declined. A throttled bind still
    // returns its chord so the caller can consume the press.
    std::optional<Keybind> handleMouse(uint32_t button, uint32_t modifiers, bool* actionExecuted = nullptr);
    bool handleWheel(WheelDirection direction, uint32_t modifiers);
    bool handleVtSwitch(uint32_t keysym, uint32_t modifiers);
    // Match the selected trigger phase without dispatching, respecting lock and keyboard inhibition permissions.
    const Keybind* matchKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, bool onRelease = false) const;
    // Mouse matching respects lock permissions but is unaffected by keyboard shortcut inhibition.
    const Keybind* matchMouse(uint32_t button, uint32_t modifiers, bool onRelease = false) const;

    PendingReleases& pendingReleases() { return m_pending; }
    bool releaseAllowed(const Keybind& bind) const;
    // Dispatch only after the release has been delivered/consumed and its interactive grab has ended. An action that
    // would confirm the visible dialog is skipped: only presses confirm.
    void executeRelease(const void* source, uint32_t code);
    void armModifierTap(const void* source, uint32_t keycode, std::span<const uint32_t> keysyms, uint32_t modifiers);
    // Other input cancels modifier-only binds; explicit release bindings stay armed.
    void cancelModifierTap() { m_pending.cancelForInput(); }

    // Combined state across independent keyboard devices. Media and brightness
    // keys commonly come from a device separate from held modifiers. An input
    // method's mirrored keyboard is not independent and is excluded.
    uint32_t modifiers(bool includeCaptured = false) const;

    std::string activeSubmap() const { return m_submaps.empty() ? std::string{} : m_submaps.back(); }
    // Distinct from activeSubmap(): the stack can hold an entry whose name is
    // empty, and the submap-reset action keys off depth, not the name.
    bool inSubmap() const { return !m_submaps.empty(); }
    void pushSubmap(const std::string& name);
    void popSubmap();

  private:
    struct Cooldown {
      std::string submap;
      uint32_t modifiers = 0;
      bool useMod = false;
      bool modifierOnly = false;
      bool onRelease = false;
      uint32_t keysym = 0;
      WheelDirection wheel{};
      uint32_t mouseButton = 0;
      std::chrono::steady_clock::time_point lastTriggered;
    };

    bool cooldownAllows(const Keybind& bind);
    // Re-evaluates alone rules on every workspace whose arrange is still pending.
    void refreshPendingAloneRules();

    Server& m_server;
    std::vector<Cooldown> m_cooldowns;
    std::vector<std::string> m_submaps;
    PendingReleases m_pending;
  };

} // namespace umbriel
