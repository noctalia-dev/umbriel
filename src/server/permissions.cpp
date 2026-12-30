#include "server/permissions.h"

#include "config/config.h"
#include "core/log.h"
#include "input/eis.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "output/output.h"
#include "scene/quit_confirm.h"
#include "server/ipc.h"
#include "server/overlays.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    bool showing(const QuitConfirm* confirm, QuitConfirm::Kind kind) {
      return confirm != nullptr && confirm->visible() && confirm->kind() == kind;
    }
  } // namespace

  QuitConfirm* Permissions::confirmation() const { return m_server.overlays().confirmation(); }

  QuitConfirm& Permissions::openConfirmation() {
    // The answer must reach the prompt, not a client that captured the input.
    if (GlobalShortcuts* shortcuts = m_server.globalShortcuts()) {
      shortcuts->suspend();
    }
    if (InputCapture* capture = m_server.inputCapture(); capture != nullptr && capture->active()) {
      capture->suspend();
    }
    return *confirmation();
  }

  void Permissions::confirmSessionQuit() { openConfirmation().show(QuitConfirm::Kind::SessionQuit); }

  void Permissions::confirmDialog(bool rememberCapture) {
    switch (confirmation()->kind()) {
    case QuitConfirm::Kind::SessionQuit:
      m_server.runtime().requestExit();
      return;
    case QuitConfirm::Kind::ScreenCastDynamic:
      confirmScreenCastDynamic();
      return;
    case QuitConfirm::Kind::InputEmulation:
      confirmInputEmulation();
      return;
    case QuitConfirm::Kind::InputCapture:
      confirmInputCapture(rememberCapture);
      return;
    case QuitConfirm::Kind::GlobalShortcuts:
      confirmGlobalShortcuts();
      return;
    }
  }

  bool Permissions::swallowsKeyRepeat() const { return showing(confirmation(), QuitConfirm::Kind::GlobalShortcuts); }

  bool Permissions::blocksVirtualKeyboard() const {
    return showing(confirmation(), QuitConfirm::Kind::InputCapture)
        || showing(confirmation(), QuitConfirm::Kind::GlobalShortcuts);
  }

  void Permissions::setScreenCastActive(bool active) {
    if (m_screenCastActive == active) {
      return;
    }
    m_screenCastActive = active;
    m_screenCastDynamicConfirmed = false;
    m_pendingScreenCastCommand.reset();
    if (showing(confirmation(), QuitConfirm::Kind::ScreenCastDynamic)) {
      confirmation()->hide();
    }
  }

  void Permissions::clearScreenCastTarget() {
    if (showing(confirmation(), QuitConfirm::Kind::ScreenCastDynamic)) {
      dismissConfirmation();
    }
    m_screenCastCommand.kind = ScreenCastCommandKind::Clear;
    m_screenCastCommand.value.clear();
    ++m_screenCastCommand.serial;
    m_server.stateEvents().changed(StateEvent::ScreenCast);
  }

  bool Permissions::requestScreenCastCommand(ScreenCastCommandKind kind, std::string value, std::string* error) {
    if (!m_screenCastActive) {
      if (error != nullptr) {
        *error = "no active screencast";
      }
      return false;
    }

    ScreenCastCommand requested{.kind = kind, .value = std::move(value)};
    if (config().screenCast.disableDynamicConfirmation || m_screenCastDynamicConfirmed) {
      if (showing(confirmation(), QuitConfirm::Kind::ScreenCastDynamic)) {
        dismissConfirmation();
      }
      m_screenCastCommand.kind = requested.kind;
      m_screenCastCommand.value = std::move(requested.value);
      ++m_screenCastCommand.serial;
      m_server.stateEvents().changed(StateEvent::ScreenCast);
      return true;
    }

    if (confirmation() == nullptr || m_server.sessionState().hidden()) {
      if (error != nullptr) {
        *error = "screencast target change confirmation is unavailable";
      }
      return false;
    }
    if (confirmation()->visible()) {
      if (confirmation()->kind() != QuitConfirm::Kind::ScreenCastDynamic) {
        if (error != nullptr) {
          *error = "another confirmation is active";
        }
        return false;
      }
      m_pendingScreenCastCommand = std::move(requested);
      confirmScreenCastDynamic();
      return true;
    }

    m_pendingScreenCastCommand = std::move(requested);
    openConfirmation().show(QuitConfirm::Kind::ScreenCastDynamic);
    return true;
  }

  bool Permissions::setScreenCastOutput(const Output& output, std::string* error) {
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

  void Permissions::confirmScreenCastDynamic() {
    if (!m_screenCastActive || !m_pendingScreenCastCommand) {
      dismissConfirmation();
      return;
    }
    ScreenCastCommand requested = std::move(*m_pendingScreenCastCommand);
    m_pendingScreenCastCommand.reset();
    m_screenCastDynamicConfirmed = true;
    if (confirmation() != nullptr) {
      confirmation()->hide();
    }
    m_screenCastCommand.kind = requested.kind;
    m_screenCastCommand.value = std::move(requested.value);
    ++m_screenCastCommand.serial;
    m_server.stateEvents().changed(StateEvent::ScreenCast);
  }

  void Permissions::dismissConfirmation() {
    m_pendingGlobalShortcutEdit.reset();
    if (m_pendingGlobalShortcutsId != 0 && m_server.globalShortcuts() != nullptr) {
      const auto id = std::exchange(m_pendingGlobalShortcutsId, 0);
      m_server.globalShortcuts()->authorizeSession(id, GlobalShortcutsBridge::Authorization::Cancelled);
    }
    if (m_pendingCaptureId != 0 && m_server.inputCapture() != nullptr) {
      const auto id = std::exchange(m_pendingCaptureId, 0);
      m_server.inputCapture()->authorizeSession(id, false);
    }
    if (m_pendingInputId != 0) {
      const auto id = std::exchange(m_pendingInputId, 0);
      m_deniedInputNames.insert(m_pendingInputName);
      kLog.info("input permission denied id={} app='{}'", id, m_pendingInputName);
      m_pendingInputName.clear();
      if (m_server.eisInput() != nullptr) {
        m_server.eisInput()->authorizeClient(id, false);
      }
    }
    if (showing(confirmation(), QuitConfirm::Kind::ScreenCastDynamic)) {
      m_pendingScreenCastCommand.reset();
    }
    if (confirmation() != nullptr) {
      confirmation()->hide();
    }
  }

  void Permissions::requestInputEmulation(uint64_t id, std::string_view name) {
    const std::string application(name);
    if ((config().input.x11InputAllow || m_allowedInputNames.contains(application))
        && !m_server.sessionState().hidden()) {
      m_server.eisInput()->authorizeClient(id, true);
      return;
    }
    if (application.empty()
        || application.size() > 256
        || m_server.sessionState().hidden()
        || m_deniedInputNames.contains(application)
        || confirmation() == nullptr
        || confirmation()->visible()) {
      m_server.eisInput()->authorizeClient(id, false);
      return;
    }
    m_pendingInputId = id;
    m_pendingInputName = application;
    std::string displayName;
    for (const unsigned char character : application) {
      displayName += character >= 32 && character < 127 ? static_cast<char>(character) : '?';
    }
    kLog.info("input permission requested id={} app='{}'", id, displayName);
    openConfirmation().showInputEmulation(displayName);
  }

  void Permissions::confirmInputEmulation() {
    if (m_pendingInputId == 0 || m_server.eisInput() == nullptr || m_server.sessionState().hidden()) {
      dismissConfirmation();
      return;
    }
    const auto id = std::exchange(m_pendingInputId, 0);
    m_allowedInputNames.insert(m_pendingInputName);
    kLog.info("input permission granted id={} app='{}'", id, m_pendingInputName);
    m_pendingInputName.clear();
    confirmation()->hide();
    m_server.eisInput()->authorizeClient(id, true);
  }

  void Permissions::cancelInputEmulation(uint64_t id) {
    if (id != m_pendingInputId) {
      return;
    }
    m_pendingInputId = 0;
    m_pendingInputName.clear();
    if (confirmation() != nullptr && confirmation()->kind() == QuitConfirm::Kind::InputEmulation) {
      confirmation()->hide();
    }
  }

  void Permissions::requestInputCapture(uint64_t id, std::string_view name, uint32_t persistMode) {
    if (m_server.sessionState().stopping()
        || m_server.lock().session() != nullptr
        || m_server.sessionState().hidden()
        || (m_server.session() != nullptr && !m_server.session()->active)
        || name.size() > 256
        || confirmation() == nullptr
        || confirmation()->visible()
        || (m_server.inputCapture() != nullptr && m_server.inputCapture()->active())) {
      m_server.inputCapture()->authorizeSession(id, false);
      return;
    }
    m_pendingCaptureId = id;
    std::string label;
    for (const unsigned char character : name) {
      label += character >= 32 && character < 127 ? static_cast<char>(character) : '?';
    }
    openConfirmation().showInputCapture(label.empty() ? "Unknown application" : label, persistMode);
    if (!confirmation()->visible()) {
      dismissConfirmation();
    }
  }

  void Permissions::confirmInputCapture(bool remember) {
    if (m_pendingCaptureId == 0
        || m_server.inputCapture() == nullptr
        || m_server.lock().session() != nullptr
        || m_server.sessionState().hidden()
        || (m_server.session() != nullptr && !m_server.session()->active)
        || (remember && (confirmation() == nullptr || !confirmation()->canRememberInputCapture()))) {
      dismissConfirmation();
      return;
    }
    const auto id = std::exchange(m_pendingCaptureId, 0);
    confirmation()->hide();
    m_server.inputCapture()->authorizeSession(id, true, remember);
  }

  void Permissions::cancelInputCapture(uint64_t id) {
    if (m_pendingCaptureId != id) {
      return;
    }
    m_pendingCaptureId = 0;
    if (confirmation() != nullptr && confirmation()->kind() == QuitConfirm::Kind::InputCapture) {
      confirmation()->hide();
    }
  }

  void Permissions::requestGlobalShortcuts(uint64_t id, std::string_view application, const GlobalShortcutBind& bind) {
    if (m_server.sessionState().stopping()
        || m_server.lock().session() != nullptr
        || m_server.sessionState().hidden()
        || (m_server.session() != nullptr && !m_server.session()->active)
        || confirmation() == nullptr
        || confirmation()->visible()
        || m_pendingGlobalShortcutsId != 0
        || (m_server.inputCapture() != nullptr && m_server.inputCapture()->active())) {
      m_server.globalShortcuts()->authorizeSession(id, GlobalShortcutsBridge::Authorization::Failed);
      return;
    }
    m_pendingGlobalShortcutsId = id;
    openConfirmation().showGlobalShortcuts(application, bind.shortcuts);
    if (!confirmation()->visible()) {
      failGlobalShortcuts();
    }
  }

  bool Permissions::requestGlobalShortcutEdit(GlobalShortcutEdit edit) {
    if (m_server.sessionState().stopping()
        || m_server.lock().session() != nullptr
        || m_server.sessionState().hidden()
        || (m_server.session() != nullptr && !m_server.session()->active)
        || confirmation() == nullptr
        || confirmation()->visible()
        || m_pendingGlobalShortcutsId != 0
        || m_pendingGlobalShortcutEdit
        || (m_server.inputCapture() != nullptr && m_server.inputCapture()->active())) {
      return false;
    }
    m_pendingGlobalShortcutEdit = std::move(edit);
    openConfirmation().showGlobalShortcuts(
        m_pendingGlobalShortcutEdit->application, m_pendingGlobalShortcutEdit->review, true
    );
    if (!confirmation()->visible()) {
      failGlobalShortcuts();
      return false;
    }
    return true;
  }

  void Permissions::confirmGlobalShortcuts() {
    if (m_pendingGlobalShortcutsId == 0 && !m_pendingGlobalShortcutEdit) {
      return;
    }
    if (m_server.sessionState().stopping()
        || m_server.lock().session() != nullptr
        || m_server.sessionState().hidden()
        || (m_server.session() != nullptr && !m_server.session()->active)
        || (m_server.inputCapture() != nullptr && m_server.inputCapture()->active())
        || confirmation() == nullptr
        || !confirmation()->visible()
        || confirmation()->kind() != QuitConfirm::Kind::GlobalShortcuts) {
      failGlobalShortcuts();
      return;
    }
    // Re-rendering can lose the dialog when no output fits it; a dialog the user cannot see cannot approve.
    if (confirmation()->refreshShortcutApproval()) {
      if (!confirmation()->visible()) {
        failGlobalShortcuts();
      }
      return;
    }
    if (!confirmation()->shortcutPageFinal()) {
      confirmation()->advanceShortcutPage();
      if (!confirmation()->visible()) {
        failGlobalShortcuts();
      }
      return;
    }
    if (auto edit = std::exchange(m_pendingGlobalShortcutEdit, std::nullopt)) {
      confirmation()->hide();
      if (!m_server.globalShortcuts()->approveEdit(*edit)) {
        kLog.warn("global shortcut edit no longer valid or could not be saved");
      }
      return;
    }
    const auto id = std::exchange(m_pendingGlobalShortcutsId, 0);
    confirmation()->hide();
    m_server.globalShortcuts()->authorizeSession(id, GlobalShortcutsBridge::Authorization::Approved);
  }

  void Permissions::failGlobalShortcuts() {
    if (m_pendingGlobalShortcutsId == 0 && !m_pendingGlobalShortcutEdit) {
      return;
    }
    m_pendingGlobalShortcutEdit.reset();
    const auto id = std::exchange(m_pendingGlobalShortcutsId, 0);
    if (confirmation() != nullptr && confirmation()->kind() == QuitConfirm::Kind::GlobalShortcuts) {
      confirmation()->hide();
    }
    if (m_server.globalShortcuts() != nullptr) {
      m_server.globalShortcuts()->authorizeSession(id, GlobalShortcutsBridge::Authorization::Failed);
    }
  }

  void Permissions::cancelGlobalShortcuts(uint64_t id) {
    if (id != m_pendingGlobalShortcutsId) {
      return;
    }
    m_pendingGlobalShortcutsId = 0;
    if (confirmation() != nullptr && confirmation()->kind() == QuitConfirm::Kind::GlobalShortcuts) {
      confirmation()->hide();
    }
  }

  void Permissions::stopFollowingScreenCast() {
    if (showing(confirmation(), QuitConfirm::Kind::ScreenCastDynamic)) {
      dismissConfirmation();
    }
    m_screenCastCommand.kind = ScreenCastCommandKind::FollowStop;
    m_screenCastCommand.value.clear();
    ++m_screenCastCommand.serial;
    m_server.stateEvents().changed(StateEvent::ScreenCast);
  }

  bool Permissions::confirmsVisibleDialog(KeybindAction action) const {
    const QuitConfirm* confirm = confirmation();
    if (confirm == nullptr || !confirm->visible()) {
      return false;
    }
    if (confirm->kind() == QuitConfirm::Kind::SessionQuit) {
      return action == KeybindAction::SessionQuit;
    }
    return confirm->kind() == QuitConfirm::Kind::ScreenCastDynamic
        && (action == KeybindAction::ScreenCastSetOutput
            || action == KeybindAction::ScreenCastSetWindow
            || action == KeybindAction::ScreenCastFollowWindow
            || action == KeybindAction::ScreenCastFollowOutput);
  }

  bool Permissions::handleKeyPress(
      std::span<const uint32_t> keysyms, uint32_t rawKeysym, uint32_t modifiers, bool modifierOnly, bool freshPress,
      bool fromVirtualKeyboard
  ) {
    const QuitConfirm* confirm = confirmation();
    if (confirm == nullptr || !confirm->visible() || modifierOnly) {
      return false;
    }

    bool enterPressed = false;
    bool rememberCapture = false;
    for (const uint32_t keysym : keysyms) {
      enterPressed = enterPressed || keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter;
      if (!fromVirtualKeyboard && confirm->canRememberInputCapture() && (keysym == XKB_KEY_r || keysym == XKB_KEY_R)) {
        rememberCapture = true;
      }
    }
    if (rememberCapture) {
      confirmDialog(true);
      return true;
    }
    if (confirm->kind() == QuitConfirm::Kind::InputEmulation) {
      // Only Enter or Escape decide, so a stray key does not deny desktop control by accident.
      const bool escapePressed = std::ranges::contains(keysyms, static_cast<uint32_t>(XKB_KEY_Escape));
      if (enterPressed) {
        confirmInputEmulation();
      } else if (escapePressed) {
        dismissConfirmation();
      }
      return true;
    }
    if (confirm->kind() == QuitConfirm::Kind::GlobalShortcuts) {
      // Each page needs a fresh physical press; repeats and virtual keyboards cannot advance or approve.
      if (!fromVirtualKeyboard && freshPress) {
        if (enterPressed) {
          confirmGlobalShortcuts();
        } else {
          dismissConfirmation();
        }
      }
      return true;
    }

    // Match without dispatching, preserving the screencast command whose warning is visible.
    for (const uint32_t keysym : keysyms) {
      const Keybind* matched = m_server.bindings().matchKey(keysym, rawKeysym, modifiers);
      if (confirm->kind() == QuitConfirm::Kind::SessionQuit
          && isScreenshotBind(matched ? matched : m_server.bindings().matchKey(keysym, rawKeysym, modifiers, true))) {
        return false;
      }
      if (matched != nullptr && confirmsVisibleDialog(matched->action)) {
        confirmDialog();
        return true;
      }
    }
    if (enterPressed) {
      confirmDialog();
      return true;
    }
    dismissConfirmation();
    return true;
  }

} // namespace umbriel
