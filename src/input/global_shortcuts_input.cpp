#include "input/global_shortcuts_input.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  GlobalShortcutsInput::GlobalShortcutsInput(const GlobalShortcutsRegistry& registry, Event event)
      : m_registry(registry), m_event(std::move(event)) {}

  // Leaves the press consumed until release, so a changed binding or promoted waiter cannot take an already-held key.
  void GlobalShortcutsInput::retire(Press& press, uint32_t timeMsec) {
    for (const auto& binding : std::exchange(press.active, {})) {
      if (m_event) {
        m_event(binding, false, timeMsec);
      }
    }
  }

  bool GlobalShortcutsInput::observeKey(const void* source, uint32_t keycode, uint32_t timeMsec, bool pressed) {
    const auto found = std::ranges::find_if(m_presses, [source, keycode](const auto& press) {
      return press.source == source && press.keycode == keycode;
    });
    if (pressed) {
      if (found == m_presses.end()) {
        m_presses.push_back({.source = source, .keycode = keycode, .active = {}});
        return false;
      }
      found->fresh = false;
      return found->consumed;
    }
    if (found == m_presses.end()) {
      return false;
    }
    const bool consumed = found->consumed;
    retire(*found, timeMsec);
    m_presses.erase(found);
    return consumed;
  }

  bool GlobalShortcutsInput::handlePress(
      const void* source, uint32_t keycode, uint32_t timeMsec, std::span<const xkb_keysym_t> keysyms,
      xkb_keysym_t rawKeysym, uint32_t modifiers
  ) {
    const auto found = std::ranges::find_if(m_presses, [source, keycode](const auto& press) {
      return press.source == source && press.keycode == keycode;
    });
    if (found == m_presses.end()) {
      return false;
    }
    if (!std::exchange(found->fresh, false)) {
      return found->consumed;
    }
    found->active = m_registry.match(keysyms, rawKeysym, modifiers);
    if (found->active.empty()) {
      return false;
    }
    found->consumed = true;
    if (m_event) {
      for (const auto& binding : found->active) {
        m_event(binding, true, timeMsec);
      }
    }
    return true;
  }

  void GlobalShortcutsInput::forgetSource(const void* source, uint32_t timeMsec) {
    for (auto& press : m_presses) {
      if (press.source == source) {
        retire(press, timeMsec);
      }
    }
    std::erase_if(m_presses, [source](const auto& press) { return press.source == source; });
  }

  void GlobalShortcutsInput::suspend(uint32_t timeMsec) {
    for (auto& press : m_presses) {
      press.fresh = false;
      retire(press, timeMsec);
    }
  }

  void GlobalShortcutsInput::reconcile(uint32_t timeMsec) {
    for (auto& press : m_presses) {
      std::erase_if(press.active, [&](const auto& binding) {
        if (m_registry.owns(binding)) {
          return false;
        }
        if (m_event) {
          m_event(binding, false, timeMsec);
        }
        return true;
      });
    }
  }

} // namespace umbriel
