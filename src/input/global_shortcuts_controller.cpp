#include "input/global_shortcuts_controller.h"

#include "config/config.h"
#include "core/log.h"
#include "core/session_state.h"
#include "input/bindings.h"
#include "input/global_shortcuts_bridge.h"
#include "input/global_shortcuts_input.h"
#include "input/global_shortcuts_store.h"
#include "input/input_capture.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

namespace umbriel {
  namespace {
    constexpr Logger kLog("global-shortcuts");

    uint32_t timeMsec() {
      return static_cast<uint32_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count()
      );
    }
  } // namespace

  struct GlobalShortcuts::Impl {
    Hooks hooks;
    GlobalShortcutsRegistry registry;
    GlobalShortcutsStore store{GlobalShortcutsStore::defaultPath()};
    GlobalShortcutsBridge bridge;
    bool configured = false;

    Impl(wl_display* display, Hooks hooks) : hooks(std::move(hooks)), bridge(display, registry, store) {}
  };

  GlobalShortcuts::GlobalShortcuts(const SessionState& state, const InputCapture& capture, const Bindings& bindings)
      : m_state(state), m_capture(capture), m_bindings(bindings) {}
  GlobalShortcuts::~GlobalShortcuts() = default;

  void GlobalShortcuts::start(wl_display* display, Hooks hooks) {
    m_impl = std::make_unique<Impl>(display, std::move(hooks));
    m_impl->bridge.setAuthorize(m_impl->hooks.authorize);
    m_impl->bridge.setAuthorizationCancelled(m_impl->hooks.authorizationCancelled);
    refreshConfig();
  }

  void GlobalShortcuts::stop() { m_impl.reset(); }

  bool GlobalShortcuts::allowed() const {
    return m_impl != nullptr
        && m_impl->configured
        && m_state.interactive()
        && !m_capture.active()
        && !m_impl->hooks.promptVisible()
        && m_bindings.applicationShortcutsAllowed();
  }

  bool GlobalShortcuts::observeKey(const void* source, uint32_t keycode, uint32_t timeMsec, bool pressed) {
    return m_impl != nullptr && m_impl->bridge.input().observeKey(source, keycode, timeMsec, pressed);
  }

  bool GlobalShortcuts::handlePress(
      const void* source, uint32_t keycode, uint32_t timeMsec, std::span<const xkb_keysym_t> keysyms,
      xkb_keysym_t rawKeysym, uint32_t modifiers
  ) {
    return allowed() && m_impl->bridge.input().handlePress(source, keycode, timeMsec, keysyms, rawKeysym, modifiers);
  }

  void GlobalShortcuts::forgetSource(const void* source) {
    if (m_impl != nullptr) {
      m_impl->bridge.input().forgetSource(source, timeMsec());
    }
  }

  void GlobalShortcuts::suspend() {
    if (m_impl != nullptr) {
      m_impl->bridge.input().suspend(timeMsec());
    }
  }

  void
  GlobalShortcuts::authorizeSession(GlobalShortcutSessionId id, GlobalShortcutsBridge::Authorization authorization) {
    if (m_impl != nullptr) {
      m_impl->bridge.authorizeSession(id, authorization);
    }
  }

  void GlobalShortcuts::refreshConfig() {
    if (m_impl == nullptr) {
      return;
    }
    std::vector<GlobalShortcutTrigger> reserved;
    for (const auto& bind : config().keybinds) {
      if (bind.submap.empty() && !bind.modifierOnly && bind.mouseButton == 0 && bind.wheel == WheelDirection::None) {
        reserved.push_back({bind.modifiers | (bind.useMod ? config().general.modMask() : 0), bind.keysym});
      }
    }
    m_impl->configured = m_impl->registry.configure(config().globalShortcuts, reserved, config().general.modMask());
    if (!m_impl->configured) {
      suspend();
      kLog.error("could not configure global shortcuts");
    }
    m_impl->bridge.dispatchChanges();
  }

  std::optional<std::vector<GlobalShortcutApplication>> GlobalShortcuts::inspect() const {
    const auto grants = m_impl->store.list();
    return grants ? std::optional{m_impl->registry.inspect(*grants)} : std::nullopt;
  }

  std::optional<GlobalShortcutEdit>
  GlobalShortcuts::prepareEdit(std::string_view application, std::span<const GlobalShortcut> assignments) const {
    const auto grants = m_impl->store.list();
    if (!grants || !m_impl->configured) {
      return std::nullopt;
    }
    GlobalShortcutEdit edit;
    edit.application = application;
    for (const auto& grant : *grants) {
      if (grant.application == application) {
        edit.before.push_back(grant);
      }
    }
    const auto after = editGlobalShortcutGrants(edit.before, application, assignments);
    if (!after || *after == edit.before) {
      return std::nullopt;
    }
    edit.after = *after;
    edit.assignments.assign(assignments.begin(), assignments.end());
    const auto inspected = m_impl->registry.inspect(*grants);
    const auto app = std::ranges::find(inspected, application, &GlobalShortcutApplication::application);
    if (app == inspected.end()) {
      return std::nullopt;
    }
    for (auto& assignment : edit.assignments) {
      bool found = false;
      for (const auto& row : app->shortcuts) {
        if (row.shortcut.id == assignment.id) {
          if (row.pending || row.shortcut.source == GlobalShortcutSource::Config) {
            return std::nullopt;
          }
          if (!found) {
            assignment.description = row.shortcut.description;
            found = true;
          }
        }
      }
      if (!found) {
        return std::nullopt;
      }
    }
    // Preview using the same reservation and ownership rules as the live registry.
    auto preview = m_impl->registry;
    preview.updateGrants(edit.after);
    const auto proposed = preview.inspect(edit.after);
    const auto next = std::ranges::find(proposed, application, &GlobalShortcutApplication::application);
    if (next == proposed.end()) {
      return std::nullopt;
    }
    for (const auto& assignment : edit.assignments) {
      const auto row =
          std::ranges::find_if(next->shortcuts, [&](const auto& entry) { return entry.shortcut.id == assignment.id; });
      if (row == next->shortcuts.end()) {
        return std::nullopt;
      }
      edit.review.push_back(row->shortcut);
    }
    return edit;
  }

  bool GlobalShortcuts::approveEdit(const GlobalShortcutEdit& edit) {
    const auto current = prepareEdit(edit.application, edit.assignments);
    if (!current
        || current->before != edit.before
        || current->after != edit.after
        || current->review != edit.review
        || !m_impl->store.editApproved(edit)) {
      return false;
    }
    m_impl->registry.updateGrants(edit.after);
    m_impl->bridge.dispatchChanges();
    return true;
  }

  bool GlobalShortcuts::revoke(std::string_view application) {
    return application == "all" ? m_impl->bridge.revokeAll() : m_impl->bridge.revokeApplication(application);
  }

} // namespace umbriel
