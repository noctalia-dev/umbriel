#include "server/permissions.h"

#include "config/config.h"
#include "core/log.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "input/eis.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "scene/desktop_output.h"
#include "server/bindings.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
    constexpr size_t kMaxApplicationName = 256;

    template <typename... Ts> struct Overloaded : Ts... {
      using Ts::operator()...;
    };
  } // namespace

  Permissions::Permissions(
      SessionContext session, QuitConfirm& dialog, const Bindings& bindings, std::function<void()> endSession
  )
      : m_session(session), m_dialog(dialog), m_bindings(bindings), m_endSession(std::move(endSession)) {}

  void Permissions::setInputEmulation(EisInput* emulation) {
    m_emulation = emulation;
    if (emulation != nullptr) {
      emulation->setAuthorize([this](uint64_t id, std::string_view name) { requestInputEmulation(id, name); });
      emulation->setAuthorizationCancelled([this](uint64_t id) { cancelInputEmulation(id); });
    }
  }

  void Permissions::setInputCapture(InputCapture* capture) {
    m_capture = capture;
    if (capture != nullptr) {
      capture->setAuthorize([this](uint64_t id, std::string_view name, uint32_t persistMode) {
        requestInputCapture(id, name, persistMode);
      });
      capture->setAuthorizationCancelled([this](uint64_t id) { cancelInputCapture(id); });
    }
  }

  void Permissions::setGlobalShortcuts(GlobalShortcuts* shortcuts) {
    m_shortcuts = shortcuts;
    if (shortcuts != nullptr) {
      shortcuts->setAuthorize([this](auto id, auto application, const auto& bind) {
        requestGlobalShortcuts(id, application, bind);
      });
      shortcuts->setAuthorizationCancelled([this](auto id) { cancelGlobalShortcuts(id); });
    }
  }

  bool Permissions::inputPromptAllowed() const {
    return m_session.state.interactive() && (m_capture == nullptr || !m_capture->active());
  }

  void Permissions::takeInputBack() {
    // The answer must reach the prompt, not a client that captured the input.
    if (m_shortcuts != nullptr) {
      m_shortcuts->suspend();
    }
    if (m_capture != nullptr && m_capture->active()) {
      m_capture->suspend();
    }
  }

  template <typename T> bool Permissions::ask(T prompt) {
    takeInputBack();
    QuitConfirm::Question asked = question(prompt);
    m_prompt = std::move(prompt);
    m_dialog.show(std::move(asked));
    if (!m_dialog.visible()) {
      refuse(Refusal::Unavailable);
      return false;
    }
    return true;
  }

  bool Permissions::askShortcuts(
      PermissionPrompt prompt, std::string_view application, std::span<const GlobalShortcutRegistration> shortcuts,
      bool editing
  ) {
    takeInputBack();
    m_dialog.showShortcuts(application, shortcuts, editing);
    m_prompt = std::move(prompt);
    if (!m_dialog.visible()) {
      refuse(Refusal::Unavailable);
      return false;
    }
    return true;
  }

  PermissionPrompt Permissions::closePrompt() {
    PermissionPrompt prompt = std::move(*std::exchange(m_prompt, std::nullopt));
    m_dialog.hide();
    return prompt;
  }

  void Permissions::refuse(Refusal refusal) {
    if (!m_prompt) {
      return;
    }
    // The dialog stays up until the client has its answer, so that no other request can open one from within.
    const PermissionPrompt prompt = std::move(*std::exchange(m_prompt, std::nullopt));
    std::visit(
        Overloaded{
            [](const SessionQuitPrompt&) {},
            [](const ScreenCastPrompt&) {},
            [](const ShortcutEditPrompt&) {},
            [this, refusal](const InputEmulationPrompt& asked) {
              if (refusal == Refusal::Denied) {
                m_deniedApplications.insert(asked.application);
              }
              kLog.info("input permission denied id={} app='{}'", asked.id, printableApplication(asked.application));
              if (m_emulation != nullptr) {
                m_emulation->authorizeClient(asked.id, false);
              }
            },
            [this](const InputCapturePrompt& asked) {
              if (m_capture != nullptr) {
                m_capture->authorizeSession(asked.id, false);
              }
            },
            [this, refusal](const ShortcutSessionPrompt& asked) {
              if (m_shortcuts != nullptr) {
                m_shortcuts->authorizeSession(
                    asked.id,
                    refusal == Refusal::Denied ? GlobalShortcutsBridge::Authorization::Cancelled
                                               : GlobalShortcutsBridge::Authorization::Failed
                );
              }
            },
        },
        prompt
    );
    m_dialog.hide();
  }

  bool Permissions::requestSessionQuit(bool skipConfirmation) {
    // While locked the dialog would be hidden behind the lock surface, so quit directly; the lock client's own UI is
    // the confirmation there. The login screen has no session to lose.
    if (!skipConfirmation && !m_session.state.hidden() && !m_session.state.login()) {
      if (!m_prompt) {
        ask(SessionQuitPrompt{});
        return true;
      }
      if (!asks<SessionQuitPrompt>()) {
        return false;
      }
    }
    m_endSession();
    return true;
  }

  void Permissions::suspendGlobalShortcuts() {
    if (shortcutsPending()) {
      refuse(Refusal::Unavailable);
    }
    if (m_shortcuts != nullptr) {
      m_shortcuts->suspend();
    }
  }

  void Permissions::suspendInputSharing() {
    suspendGlobalShortcuts();
    if (m_capture != nullptr) {
      m_capture->suspend();
    }
    if (asks<InputCapturePrompt>()) {
      refuse(Refusal::Denied);
    }
  }

  void Permissions::setSessionHidden(bool hidden) {
    if (hidden) {
      refuse(Refusal::Denied);
      suspendInputSharing();
    }
    if (m_emulation != nullptr) {
      m_emulation->setSessionLocked(hidden);
    }
  }

  void Permissions::setScreenCastActive(bool active) {
    if (m_screenCastActive == active) {
      return;
    }
    m_screenCastActive = active;
    m_screenCastDynamicConfirmed = false;
    if (asks<ScreenCastPrompt>()) {
      closePrompt();
    }
  }

  void Permissions::publishScreenCast(ScreenCastCommandKind kind, std::string value) {
    m_screenCastCommand.kind = kind;
    m_screenCastCommand.value = std::move(value);
    ++m_screenCastCommand.serial;
    m_session.events.changed(StateEvent::ScreenCast);
  }

  void Permissions::overrideScreenCast(ScreenCastCommandKind kind) {
    if (asks<ScreenCastPrompt>()) {
      closePrompt();
    }
    publishScreenCast(kind, {});
  }

  bool Permissions::requestScreenCastCommand(ScreenCastCommandKind kind, std::string value, std::string* error) {
    const auto reject = [error](const char* message) {
      if (error != nullptr) {
        *error = message;
      }
      return false;
    };
    if (!m_screenCastActive) {
      return reject("no active screencast");
    }

    // Repeating a target change while its warning is up confirms it.
    const bool approved = config().screenCast.disableDynamicConfirmation || m_screenCastDynamicConfirmed;
    if (approved || (asks<ScreenCastPrompt>() && !m_session.state.hidden())) {
      if (asks<ScreenCastPrompt>()) {
        closePrompt();
      }
      m_screenCastDynamicConfirmed = m_screenCastDynamicConfirmed || !approved;
      publishScreenCast(kind, std::move(value));
      return true;
    }

    if (m_session.state.hidden()) {
      return reject("screencast target change confirmation is unavailable");
    }
    if (m_prompt) {
      return reject("another confirmation is active");
    }
    ask(ScreenCastPrompt{.kind = kind, .value = std::move(value)});
    return true;
  }

  bool Permissions::setScreenCastOutput(const DesktopOutput& output, std::string* error) {
    return requestScreenCastCommand(ScreenCastCommandKind::SetOutput, output.wlr()->name, error);
  }

  bool Permissions::setScreenCastWindow(const View& view, std::string* error) {
    const char* identifier = view.extForeignIdentifier();
    if (identifier == nullptr) {
      if (error != nullptr) {
        *error = "window has no capture identifier";
      }
      return false;
    }
    return requestScreenCastCommand(ScreenCastCommandKind::SetWindow, identifier, error);
  }

  bool Permissions::followScreenCastWindow(std::string* error) {
    return requestScreenCastCommand(ScreenCastCommandKind::FollowWindow, {}, error);
  }

  bool Permissions::followScreenCastOutput(std::string* error) {
    return requestScreenCastCommand(ScreenCastCommandKind::FollowOutput, {}, error);
  }

  void Permissions::requestInputEmulation(uint64_t id, std::string_view name) {
    std::string application(name);
    if ((config().input.x11InputAllow || m_allowedApplications.contains(application)) && !m_session.state.hidden()) {
      m_emulation->authorizeClient(id, true);
      return;
    }
    if (application.empty()
        || application.size() > kMaxApplicationName
        || m_session.state.hidden()
        || m_deniedApplications.contains(application)
        || m_dialog.visible()) {
      m_emulation->authorizeClient(id, false);
      return;
    }
    kLog.info("input permission requested id={} app='{}'", id, printableApplication(application));
    ask(InputEmulationPrompt{.id = id, .application = std::move(application)});
  }

  void Permissions::confirmInputEmulation() {
    if (m_emulation == nullptr || m_session.state.hidden()) {
      refuse(Refusal::Denied);
      return;
    }
    const auto asked = std::get<InputEmulationPrompt>(closePrompt());
    m_allowedApplications.insert(asked.application);
    kLog.info("input permission granted id={} app='{}'", asked.id, printableApplication(asked.application));
    m_emulation->authorizeClient(asked.id, true);
  }

  void Permissions::cancelInputEmulation(uint64_t id) {
    if (asksFor<InputEmulationPrompt>(id)) {
      closePrompt();
    }
  }

  void Permissions::requestInputCapture(uint64_t id, std::string_view name, uint32_t persistMode) {
    if (!inputPromptAllowed() || name.size() > kMaxApplicationName || m_dialog.visible()) {
      m_capture->authorizeSession(id, false);
      return;
    }
    ask(InputCapturePrompt{.id = id, .application = std::string(name), .persistMode = persistMode});
  }

  void Permissions::confirmInputCapture(bool remember) {
    if (m_capture == nullptr || !m_session.state.interactive()) {
      refuse(Refusal::Denied);
      return;
    }
    const auto asked = std::get<InputCapturePrompt>(closePrompt());
    m_capture->authorizeSession(asked.id, true, remember);
  }

  void Permissions::cancelInputCapture(uint64_t id) {
    if (asksFor<InputCapturePrompt>(id)) {
      closePrompt();
    }
  }

  void Permissions::requestGlobalShortcuts(uint64_t id, std::string_view application, const GlobalShortcutBind& bind) {
    if (!inputPromptAllowed() || m_dialog.visible()) {
      m_shortcuts->authorizeSession(id, GlobalShortcutsBridge::Authorization::Failed);
      return;
    }
    askShortcuts(ShortcutSessionPrompt{.id = id}, application, bind.shortcuts, false);
  }

  bool Permissions::requestGlobalShortcutEdit(GlobalShortcutEdit edit) {
    if (!inputPromptAllowed() || m_dialog.visible()) {
      return false;
    }
    const std::string application = edit.application;
    const std::vector<GlobalShortcutRegistration> review = edit.review;
    return askShortcuts(ShortcutEditPrompt{.edit = std::move(edit)}, application, review, true);
  }

  void Permissions::confirmGlobalShortcuts() {
    if (!inputPromptAllowed()) {
      refuse(Refusal::Unavailable);
      return;
    }
    // Rendering the review again can lose the dialog when no output fits it; a dialog the user cannot see cannot
    // approve.
    if (m_dialog.refreshShortcuts()) {
      if (!m_dialog.visible()) {
        refuse(Refusal::Unavailable);
      }
      return;
    }
    if (!m_dialog.shortcutPageFinal()) {
      m_dialog.advanceShortcutPage();
      if (!m_dialog.visible()) {
        refuse(Refusal::Unavailable);
      }
      return;
    }
    const PermissionPrompt prompt = closePrompt();
    if (const auto* asked = std::get_if<ShortcutEditPrompt>(&prompt)) {
      if (!m_shortcuts->approveEdit(asked->edit)) {
        kLog.warn("global shortcut edit no longer valid or could not be saved");
      }
      return;
    }
    m_shortcuts->authorizeSession(
        std::get<ShortcutSessionPrompt>(prompt).id, GlobalShortcutsBridge::Authorization::Approved
    );
  }

  void Permissions::cancelGlobalShortcuts(uint64_t id) {
    if (asksFor<ShortcutSessionPrompt>(id)) {
      closePrompt();
    }
  }

  void Permissions::confirm(bool rememberCapture) {
    std::visit(
        Overloaded{
            [this](const SessionQuitPrompt&) { m_endSession(); },
            [this](const ScreenCastPrompt&) {
              auto asked = std::get<ScreenCastPrompt>(closePrompt());
              m_screenCastDynamicConfirmed = true;
              publishScreenCast(asked.kind, std::move(asked.value));
            },
            [this](const InputEmulationPrompt&) { confirmInputEmulation(); },
            [this, rememberCapture](const InputCapturePrompt&) { confirmInputCapture(rememberCapture); },
            [this](const ShortcutSessionPrompt&) { confirmGlobalShortcuts(); },
            [this](const ShortcutEditPrompt&) { confirmGlobalShortcuts(); },
        },
        *m_prompt
    );
  }

  void Permissions::handlePointerPress() {
    // A stray click must not deny desktop control; only Escape does.
    if (!asks<InputEmulationPrompt>()) {
      refuse(Refusal::Denied);
    }
  }

  void Permissions::handleDialogLost() { refuse(Refusal::Unavailable); }

  bool Permissions::confirmsVisibleDialog(KeybindAction action) const {
    if (asks<SessionQuitPrompt>()) {
      return action == KeybindAction::SessionQuit;
    }
    return asks<ScreenCastPrompt>()
        && (action == KeybindAction::ScreenCastSetOutput
            || action == KeybindAction::ScreenCastSetWindow
            || action == KeybindAction::ScreenCastFollowWindow
            || action == KeybindAction::ScreenCastFollowOutput);
  }

  bool Permissions::handleKeyPress(
      std::span<const uint32_t> keysyms, uint32_t rawKeysym, uint32_t modifiers, bool modifierOnly, bool freshPress,
      bool fromVirtualKeyboard
  ) {
    if (!m_prompt || modifierOnly) {
      return false;
    }

    const auto pressed = [keysyms](auto... wanted) {
      return std::ranges::any_of(keysyms, [=](uint32_t keysym) {
        return ((keysym == static_cast<uint32_t>(wanted)) || ...);
      });
    };
    const bool enterPressed = pressed(XKB_KEY_Return, XKB_KEY_KP_Enter);
    if (const auto* capture = std::get_if<InputCapturePrompt>(&*m_prompt);
        capture != nullptr && capture->canRemember() && !fromVirtualKeyboard && pressed(XKB_KEY_r, XKB_KEY_R)) {
      confirm(true);
      return true;
    }
    if (asks<InputEmulationPrompt>()) {
      // Only Enter or Escape decide, so a stray key does not deny desktop control by accident.
      if (enterPressed) {
        confirm();
      } else if (pressed(XKB_KEY_Escape)) {
        refuse(Refusal::Denied);
      }
      return true;
    }
    if (shortcutsPending()) {
      // Each page needs a fresh physical press; repeats and virtual keyboards cannot advance or approve.
      if (!fromVirtualKeyboard && freshPress) {
        if (enterPressed) {
          confirm();
        } else {
          refuse(Refusal::Denied);
        }
      }
      return true;
    }

    // Match without dispatching, preserving the screencast command whose warning is visible.
    for (const uint32_t keysym : keysyms) {
      const Keybind* matched = m_bindings.matchKey(keysym, rawKeysym, modifiers);
      if (asks<SessionQuitPrompt>()
          && isScreenshotBind(matched ? matched : m_bindings.matchKey(keysym, rawKeysym, modifiers, true))) {
        return false;
      }
      if (matched != nullptr && confirmsVisibleDialog(matched->action)) {
        confirm();
        return true;
      }
    }
    if (enterPressed) {
      confirm();
    } else {
      refuse(Refusal::Denied);
    }
    return true;
  }

} // namespace umbriel
