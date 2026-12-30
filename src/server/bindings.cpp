#include "server/bindings.h"

#include "config/chord.h"
#include "config/store.h"
#include "input/cursor.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/modifier_tap.h"
#include "input/seat.h"
#include "input/shortcut_keysym.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "server/actions.h"
#include "server/keyboards.h"
#include "server/overlays.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <string>
#include <string_view>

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

  void Bindings::reload() {
    m_cooldowns.clear();
    m_pending.reconcileReleaseBinds(config().keybinds);
  }

  bool Bindings::handleVtSwitch(uint32_t keysym, uint32_t modifiers) {
    if (m_server.session() == nullptr) {
      return false;
    }

    unsigned vt = 0;
    if (keysym >= XKB_KEY_XF86Switch_VT_1 && keysym <= XKB_KEY_XF86Switch_VT_12) {
      vt = 1 + (keysym - XKB_KEY_XF86Switch_VT_1);
    } else if (
        (modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)) == (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)
        && keysym >= XKB_KEY_F1
        && keysym <= XKB_KEY_F12
    ) {
      vt = 1 + (keysym - XKB_KEY_F1);
    }

    if (vt == 0) {
      return false;
    }

    if (m_server.globalShortcuts() != nullptr) {
      m_server.globalShortcuts()->suspend();
    }
    if (m_server.inputCapture() != nullptr) {
      m_server.inputCapture()->suspend();
    }
    if (!wlr_session_change_vt(m_server.session(), vt)) {
      wlr_log(WLR_ERROR, "failed to switch to VT %u", vt);
    }
    return true;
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

  // An action's reply and the inspection after it see alone rules for its final layout, before the arrange that a
  // sleeping output may not run for a while. Running once per action keeps intermediate layouts out of the rules.
  void Bindings::refreshPendingAloneRules() {
    for (const DesktopOutput* output : m_server.desktopOutputs().all()) {
      WorkspaceGroup* group = m_server.workspaceInventory().groupOn(output);
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (Workspace* workspace = group->workspaceAt(index); workspace != nullptr && workspace->arrangePending()) {
          workspace->refreshAloneRuleStates();
        }
      }
    }
    if (m_server.scratchpadManager() != nullptr) {
      for (Workspace* workspace : m_server.scratchpadManager()->workspaces()) {
        if (workspace->arrangePending()) {
          workspace->refreshAloneRuleStates();
        }
      }
    }
  }

  bool Bindings::execute(const Keybind& bind, std::string* error, bool* cooldownBlocked) {
    if (error != nullptr) {
      error->clear();
    }
    if (cooldownBlocked != nullptr) {
      *cooldownBlocked = false;
    }
    if (bind.action == KeybindAction::None) {
      return false;
    }
    if (bind.cooldownMs > 0 && !cooldownAllows(bind)) {
      if (cooldownBlocked != nullptr) {
        *cooldownBlocked = true;
      }
      return false;
    }
    const ActionHandlerFn handler = actionHandlerFor(bind.action);
    if (handler == nullptr) {
      if (error != nullptr) {
        *error = "action has no handler";
      }
      return false;
    }
    // Config reload may replace the keybind storage while its action runs, so
    // retain the transition before dispatching the primary action.
    const std::optional<SubmapArg> submapAfter = bind.submapAfter;
    Overview* overview = m_server.overview();
    bool handled = overview != nullptr && overview->handleKeybindAction(bind.action);
    if (!handled) {
      handled = handler(m_server, bind, error);
    }
    refreshPendingAloneRules();
    if (!submapAfter.has_value()) {
      return handled;
    }
    if (isSubmapReset(*submapAfter)) {
      if (inSubmap()) {
        popSubmap();
      }
    } else {
      pushSubmap(submapAfter->name);
    }
    return true;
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
      if (m_server.sessionState().hidden() && !bind.allowWhenLocked) {
        continue;
      }
      if (m_server.shortcutsInhibitors().active() && !bind.allowWhenInhibited) {
        continue;
      }
      if (bind.submap != currentSubmap) {
        if (m_submaps.empty() || !bind.submap.empty() || !isSubmapResetBind(bind)) {
          continue;
        }
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? m_server.modKey() : 0);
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
    if (!m_server.permissions().confirmsVisibleDialog(pending->action)) {
      execute(*pending);
    }
  }

  bool Bindings::releaseAllowed(const Keybind& bind) const {
    return (!m_server.sessionState().hidden() || bind.allowWhenLocked)
        && (bind.mouseButton != 0 || !m_server.shortcutsInhibitors().active() || bind.allowWhenInhibited);
  }

  const Keybind* Bindings::matchKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers, bool onRelease) const {
    const std::string_view currentSubmap = m_submaps.empty() ? std::string_view{} : m_submaps.back();
    uint32_t held = m_server.overview() != nullptr ? modifiers & m_server.overview()->switcher().heldModifiers() : 0;
    if (m_server.cursor() && !m_server.cursor()->grab().isPassthrough()) {
      held |= modifiers & m_server.modKey();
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
      if (m_server.sessionState().hidden() && !bind.allowWhenLocked) {
        continue;
      }
      if (m_server.shortcutsInhibitors().active() && !bind.allowWhenInhibited) {
        continue;
      }
      if (bind.modifierOnly || (held == 0 && bind.onRelease != onRelease)) {
        continue;
      }
      if (bind.wheel != WheelDirection::None || bind.mouseButton != 0) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? m_server.modKey() : 0);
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

  uint32_t Bindings::modifiers(bool includeCaptured) const {
    if (!includeCaptured && m_server.inputCapture() != nullptr && (m_server.inputCapture()->capabilities() & 1U) != 0) {
      return 0;
    }
    uint32_t modifiers = 0;
    for (const auto& keyboard : m_server.keyboards().all()) {
      if (keyboard == nullptr
          || keyboard->wlr() == nullptr
          || (m_server.inputMethodRelay() != nullptr && m_server.inputMethodRelay()->ownsKeyboard(keyboard->wlr()))) {
        continue;
      }
      // Input-method-owned virtual keyboards mirror events that already ran
      // through shortcut matching. Their last mask can also outlive the grab,
      // so folding it back in can turn a later plain key into a stale chord.
      modifiers |= wlr_keyboard_get_modifiers(keyboard->wlr());
    }
    return modifiers;
  }

  std::optional<Keybind> Bindings::handleKey(uint32_t keysym, uint32_t rawKeysym, uint32_t modifiers) {
    const Keybind* bind = matchKey(keysym, rawKeysym, modifiers);
    if (bind == nullptr) {
      return std::nullopt;
    }
    const Keybind matched = *bind;
    bool cooldownBlocked = false;
    const bool handled = execute(matched, nullptr, &cooldownBlocked);
    // A rejected screenshot still owns the shortcut, including its release (input/screenshot).
    return handled || cooldownBlocked || isScreenshotBind(&matched) ? std::optional<Keybind>{matched} : std::nullopt;
  }

  bool Bindings::handleWheel(WheelDirection direction, uint32_t modifiers) {
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const std::string_view currentSubmap = m_submaps.empty() ? std::string_view{} : m_submaps.back();

    for (const Keybind& bind : config().keybinds) {
      if (bind.submap != currentSubmap) {
        continue;
      }
      if (m_server.sessionState().hidden() && !bind.allowWhenLocked) {
        continue;
      }
      if (bind.wheel != direction) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? m_server.modKey() : 0);
      if (effective != expected) {
        continue;
      }
      return execute(bind);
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
      if (m_server.sessionState().hidden() && !bind.allowWhenLocked) {
        continue;
      }
      // Non-mouse binds carry 0 here, which never equals a BTN_* code.
      if (bind.mouseButton != canonicalMouseButton(button) || bind.onRelease != onRelease) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? m_server.modKey() : 0);
      if (effective != expected) {
        continue;
      }
      return &bind;
    }

    return nullptr;
  }

  std::optional<Keybind> Bindings::handleMouse(uint32_t button, uint32_t modifiers, bool* actionExecuted) {
    if (actionExecuted != nullptr) {
      *actionExecuted = false;
    }
    const Keybind* bind = matchMouse(button, modifiers);
    if (bind == nullptr) {
      return std::nullopt;
    }
    const Keybind matched = *bind;
    bool cooldownBlocked = false;
    const bool handled = execute(matched, nullptr, &cooldownBlocked);
    if (actionExecuted != nullptr) {
      *actionExecuted = handled;
    }
    return handled || cooldownBlocked || isScreenshotBind(&matched) ? std::optional<Keybind>{matched} : std::nullopt;
  }

  void Bindings::pushSubmap(const std::string& name) {
    m_submaps.push_back(name);
    m_server.stateEvents().changed(StateEvent::Submap);
  }

  void Bindings::popSubmap() {
    if (!m_submaps.empty()) {
      m_submaps.pop_back();
      m_server.stateEvents().changed(StateEvent::Submap);
    }
  }

} // namespace umbriel
