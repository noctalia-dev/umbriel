#pragma once

#include "core/session_context.h"
#include "input/pending_releases.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace umbriel {
  class Keyboards;
  class Overview;
  class PointerHold;
  class ShortcutsInhibitors;
  enum class KeybindAction;
  enum class WheelDirection;
  struct Keybind;

  // What became of a triggered bind. A declined one leaves its input to whoever comes next, a throttled one still owns
  // it.
  enum class BindOutcome : uint8_t { Declined, Consumed, Throttled };

  // Matches keys, buttons and wheel steps to binds, and decides whether a triggered bind runs now: submaps, cooldowns,
  // binds that wait for a release, modifier taps, and what a locked session or an inhibitor lets through.
  class Bindings {
  public:
    struct Hooks {
      // Runs an action. Returns whether it was consumed; a failure to report goes to the string, when given.
      std::function<bool(const Keybind&, std::string*)> run;
      // Whether an action would confirm the prompt on screen.
      std::function<bool(KeybindAction)> confirmsPrompt;
    };

    Bindings(
        SessionContext session, Overview& overview, const PointerHold& hold, const ShortcutsInhibitors& inhibitors,
        const Keyboards& keyboards, Hooks hooks
    );

    Bindings(const Bindings&) = delete;
    Bindings& operator=(const Bindings&) = delete;

    // The modifiers held on any keyboard. None while an input capture has the keyboards.
    uint32_t modifiers() const;

    // Runs a bind that a key, button, hot corner, hot edge or title bar triggered, then enters or leaves the submap it
    // names.
    BindOutcome execute(const Keybind& bind);

    // Drops state that refers to binds the configuration no longer has.
    void reload();

    // The bind a press ran or was held back by. Nothing when none matched or its action declined.
    struct BoundPress {
      Keybind bind;
      BindOutcome outcome;
    };
    std::optional<BoundPress> handleKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers);
    std::optional<BoundPress> handleMouse(uint32_t button, uint32_t modifiers);
    bool handleWheel(WheelDirection direction, uint32_t modifiers);
    // Match the selected trigger phase without dispatching, respecting lock and keyboard inhibition permissions.
    const Keybind* matchKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, bool onRelease = false) const;
    // Mouse matching respects lock permissions but is unaffected by keyboard shortcut inhibition.
    const Keybind* matchMouse(uint32_t button, uint32_t modifiers, bool onRelease = false) const;
    // A bind of the active submap takes this wheel step.
    bool bindsWheel(WheelDirection direction, uint32_t modifiers) const;

    PendingReleases& pendingReleases() { return m_pending; }
    // Dispatch only after the release has been delivered/consumed and its interactive grab has ended. An action that
    // would confirm the visible dialog is skipped: only presses confirm.
    void executeRelease(const void* source, uint32_t code);
    void armModifierTap(const void* source, uint32_t keycode, std::span<const uint32_t> keysyms, uint32_t modifiers);
    // Other input cancels modifier-only binds; explicit release bindings stay armed.
    void cancelModifierTap() { m_pending.cancelForInput(); }
    // Whether a held bind that repeats may run again.
    bool repeatAllowed(const Keybind& bind) const;
    // Shortcuts registered by applications come after ours: they stand back for submaps and inhibitors.
    bool applicationShortcutsAllowed() const;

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
    std::optional<BoundPress> press(const Keybind* bind);
    bool releaseAllowed(const Keybind& bind) const;

    SessionContext m_session;
    Overview& m_overview;
    const PointerHold& m_hold;
    const ShortcutsInhibitors& m_inhibitors;
    const Keyboards& m_keyboards;
    Hooks m_hooks;
    std::vector<Cooldown> m_cooldowns;
    std::vector<std::string> m_submaps;
    PendingReleases m_pending;
  };

} // namespace umbriel
