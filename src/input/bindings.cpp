#include "input/bindings.h"

#include "config/chord.h"
#include "config/store.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "input/keyboards.h"
#include "input/modifier_tap.h"
#include "input/shortcut_keysym.h"
#include "input/shortcuts_inhibitors.h"
#include "overview/overview.h"
#include "view/pointer_hold.h"
#include "wlr.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {
  namespace {
    uint32_t modifierMaskForKeysym(uint32_t keysym) {
      switch (keysym) {
      case XKB_KEY_Shift_L:
      case XKB_KEY_Shift_R:
        return WLR_MODIFIER_SHIFT;
      case XKB_KEY_Control_L:
      case XKB_KEY_Control_R:
        return WLR_MODIFIER_CTRL;
      case XKB_KEY_Alt_L:
      case XKB_KEY_Alt_R:
        return WLR_MODIFIER_ALT;
      case XKB_KEY_Super_L:
      case XKB_KEY_Super_R:
        return WLR_MODIFIER_LOGO;
      default:
        return 0;
      }
    }
  } // namespace

  Bindings::Bindings(
      SessionContext session, Overview& overview, const PointerHold& hold, const ShortcutsInhibitors& inhibitors,
      const Keyboards& keyboards, Hooks hooks
  )
      : m_session(session), m_overview(overview), m_hold(hold), m_inhibitors(inhibitors), m_keyboards(keyboards),
        m_hooks(std::move(hooks)) {}

  uint32_t Bindings::modifiers() const { return m_keyboards.captured() ? 0 : m_keyboards.modifiers(); }

  void Bindings::reload() {
    m_cooldowns.clear();
    m_pending.reconcileReleaseBinds(config().keybinds);
  }

  bool Bindings::cooldownAllows(const Keybind& bind) {
    if (bind.cooldownMs <= 0) {
      return true;
    }
    using Clock = std::chrono::steady_clock;
    const Clock::time_point now = Clock::now();
    const auto it = std::ranges::find_if(m_cooldowns, [&bind](const Cooldown& cooldown) {
      return cooldown.submap == bind.submap
          && cooldown.modifiers == bind.modifiers
          && cooldown.useMod == bind.useMod
          && cooldown.modifierOnly == bind.modifierOnly
          && cooldown.onRelease == bind.onRelease
          && cooldown.keysym == bind.keysym
          && cooldown.wheel == bind.wheel
          && cooldown.mouseButton == bind.mouseButton;
    });
    if (it != m_cooldowns.end()) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->lastTriggered).count();
      if (elapsed < bind.cooldownMs) {
        return false;
      }
      it->lastTriggered = now;
      return true;
    }
    m_cooldowns.push_back({
        .submap = bind.submap,
        .modifiers = bind.modifiers,
        .useMod = bind.useMod,
        .modifierOnly = bind.modifierOnly,
        .onRelease = bind.onRelease,
        .keysym = bind.keysym,
        .wheel = bind.wheel,
        .mouseButton = bind.mouseButton,
        .lastTriggered = now,
    });
    return true;
  }

  BindOutcome Bindings::execute(const Keybind& bind) {
    if (bind.action == KeybindAction::None) {
      return BindOutcome::Declined;
    }
    if (!cooldownAllows(bind)) {
      return BindOutcome::Throttled;
    }
    // Config reload may replace the keybind storage while its action runs, so
    // retain the transition before dispatching the primary action.
    const std::optional<SubmapArg> submapAfter = bind.submapAfter;
    const bool handled = m_hooks.run(bind, nullptr);
    if (!submapAfter.has_value()) {
      return handled ? BindOutcome::Consumed : BindOutcome::Declined;
    }
    if (isSubmapReset(*submapAfter)) {
      if (inSubmap()) {
        popSubmap();
      }
    } else {
      pushSubmap(submapAfter->name);
    }
    return BindOutcome::Consumed;
  }

  void Bindings::armModifierTap(
      const void* source, uint32_t keycode, std::span<const uint32_t> keysyms, uint32_t modifiers
  ) {
    if (m_pending.cancelForInput()) {
      return;
    }

    uint32_t pressedModifier = 0;
    for (const uint32_t keysym : keysyms) {
      pressedModifier |= modifierMaskForKeysym(keysym);
    }
    if (pressedModifier == 0) {
      return;
    }

    const std::string_view currentSubmap = m_submaps.empty() ? std::string_view{} : m_submaps.back();
    for (const Keybind& bind : config().keybinds) {
      if (!bind.modifierOnly) {
        continue;
      }
      if (m_session.state.hidden() && !bind.allowWhenLocked) {
        continue;
      }
      if (m_inhibitors.active() && !bind.allowWhenInhibited) {
        continue;
      }
      if (bind.submap != currentSubmap) {
        if (m_submaps.empty() || !bind.submap.empty() || !isSubmapResetBind(bind)) {
          continue;
        }
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? config().general.modMask() : 0);
      if (modifierTapPressMatches(modifiers, pressedModifier, expected)) {
        m_pending.armRelease(source, keycode, bind);
        return;
      }
    }
  }

  void Bindings::executeRelease(const void* source, uint32_t code) {
    auto pending = m_pending.takeRelease(source, code);
    if (!pending || !releaseAllowed(*pending)) {
      return;
    }
    if (!m_hooks.confirmsPrompt(pending->action)) {
      execute(*pending);
    }
  }

  bool Bindings::releaseAllowed(const Keybind& bind) const {
    return (!m_session.state.hidden() || bind.allowWhenLocked)
        && (bind.mouseButton != 0 || !m_inhibitors.active() || bind.allowWhenInhibited);
  }

  const Keybind* Bindings::matchKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, bool onRelease) const {
    const std::string_view currentSubmap = m_submaps.empty() ? std::string_view{} : m_submaps.back();
    uint32_t held = modifiers & m_overview.switcher().heldModifiers();
    if (!m_hold.none()) {
      held |= modifiers & config().general.modMask();
    }
    const Keybind* screenshot = nullptr;
    bool exactChord = false;

    for (const Keybind& bind : config().keybinds) {
      if (bind.submap != currentSubmap) {
        // Allow `submap reset` from the default context to always match, so users
        // can define a global emergency exit.
        if (!m_submaps.empty() && bind.submap.empty() && isSubmapResetBind(bind)) {
          // Fall through to match below.
        } else {
          continue;
        }
      }
      if (m_session.state.hidden() && !bind.allowWhenLocked) {
        continue;
      }
      if (m_inhibitors.active() && !bind.allowWhenInhibited) {
        continue;
      }
      if (bind.modifierOnly || (held == 0 && bind.onRelease != onRelease)) {
        continue;
      }
      if (bind.wheel != WheelDirection::None || bind.mouseButton != 0) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? config().general.modMask() : 0);
      if (matchesShortcutKeysym(expected, bind.keysym, modifiers, keysym, rawKeysym)) {
        if (bind.onRelease == onRelease) {
          return &bind;
        }
        // An explicit chord owns both phases, even if it only binds one (overview/window_switcher).
        exactChord = true;
      } else if (
          held != 0
          && bind.onRelease == onRelease
          && screenshot == nullptr
          && isScreenshotBind(&bind)
          && matchesShortcutKeysym(expected, bind.keysym, modifiers & ~held, keysym, rawKeysym)
      ) {
        screenshot = &bind;
      }
    }

    return exactChord ? nullptr : screenshot;
  }

  std::optional<Bindings::BoundPress> Bindings::press(const Keybind* bind) {
    if (bind == nullptr) {
      return std::nullopt;
    }
    BoundPress bound{.bind = *bind, .outcome = BindOutcome::Declined};
    bound.outcome = execute(bound.bind);
    // A rejected screenshot still owns the shortcut, including its release (input/screenshot).
    if (bound.outcome == BindOutcome::Declined && !isScreenshotBind(&bound.bind)) {
      return std::nullopt;
    }
    return bound;
  }

  std::optional<Bindings::BoundPress> Bindings::handleKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers) {
    return press(matchKey(keysym, rawKeysym, modifiers));
  }

  std::optional<Bindings::BoundPress> Bindings::handleMouse(uint32_t button, uint32_t modifiers) {
    return press(matchMouse(button, modifiers));
  }

  bool Bindings::handleWheel(WheelDirection direction, uint32_t modifiers) {
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const std::string_view currentSubmap = m_submaps.empty() ? std::string_view{} : m_submaps.back();

    for (const Keybind& bind : config().keybinds) {
      if (bind.submap != currentSubmap) {
        continue;
      }
      if (m_session.state.hidden() && !bind.allowWhenLocked) {
        continue;
      }
      if (bind.wheel != direction) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? config().general.modMask() : 0);
      if (effective != expected) {
        continue;
      }
      return execute(bind) == BindOutcome::Consumed;
    }

    return false;
  }

  const Keybind* Bindings::matchMouse(uint32_t button, uint32_t modifiers, bool onRelease) const {
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const std::string_view currentSubmap = m_submaps.empty() ? std::string_view{} : m_submaps.back();

    for (const Keybind& bind : config().keybinds) {
      if (bind.submap != currentSubmap) {
        continue;
      }
      if (m_session.state.hidden() && !bind.allowWhenLocked) {
        continue;
      }
      // Non-mouse binds carry 0 here, which never equals a BTN_* code.
      if (bind.mouseButton != canonicalMouseButton(button) || bind.onRelease != onRelease) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? config().general.modMask() : 0);
      if (effective != expected) {
        continue;
      }
      return &bind;
    }

    return nullptr;
  }

  bool Bindings::bindsWheel(WheelDirection direction, uint32_t modifiers) const {
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    return std::ranges::any_of(config().keybinds, [&](const Keybind& bind) {
      return bind.submap == activeSubmap()
          && bind.wheel == direction
          && effective == (bind.modifiers | (bind.useMod ? config().general.modMask() : 0));
    });
  }

  bool Bindings::repeatAllowed(const Keybind& bind) const {
    return (!m_session.state.hidden() || bind.allowWhenLocked) && (!m_inhibitors.active() || bind.allowWhenInhibited);
  }

  bool Bindings::applicationShortcutsAllowed() const { return !inSubmap() && !m_inhibitors.active(); }

  void Bindings::pushSubmap(const std::string& name) {
    m_submaps.push_back(name);
    m_session.events.changed(StateEvent::Submap);
  }

  void Bindings::popSubmap() {
    if (!m_submaps.empty()) {
      m_submaps.pop_back();
      m_session.events.changed(StateEvent::Submap);
    }
  }

} // namespace umbriel
