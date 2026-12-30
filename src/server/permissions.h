#pragma once

#include "input/global_shortcuts.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>

namespace umbriel {
  class Output;
  class QuitConfirm;
  class Server;
  class View;
  enum class KeybindAction;

  enum class ScreenCastCommandKind : uint8_t {
    Clear,
    SetOutput,
    SetWindow,
    FollowWindow,
    FollowOutput,
    FollowStop,
  };

  struct ScreenCastCommand {
    ScreenCastCommandKind kind = ScreenCastCommandKind::Clear;
    std::string value;
    uint64_t serial = 0;
  };

  // Owns permission prompts: the dynamic screen cast target, input emulation, input capture, and global shortcut
  // approvals, what the confirmation dialog means for each, and how a key press answers it.
  class Permissions {
  public:
    explicit Permissions(Server& server) : m_server(server) {}

    Permissions(const Permissions&) = delete;
    Permissions& operator=(const Permissions&) = delete;

    const ScreenCastCommand& screenCastCommand() const { return m_screenCastCommand; }
    void setScreenCastActive(bool active);
    void clearScreenCastTarget();
    bool setScreenCastOutput(const Output& output, std::string* error = nullptr);
    bool setScreenCastWindow(const View& view, std::string* error = nullptr);
    bool followScreenCastWindow(std::string* error = nullptr);
    bool followScreenCastOutput(std::string* error = nullptr);
    void stopFollowingScreenCast();

    void requestInputEmulation(uint64_t id, std::string_view name);
    void cancelInputEmulation(uint64_t id);
    void requestInputCapture(uint64_t id, std::string_view name, uint32_t persistMode);
    void cancelInputCapture(uint64_t id);
    bool captureApprovalPending() const { return m_pendingCaptureId != 0; }
    void requestGlobalShortcuts(uint64_t id, std::string_view application, const GlobalShortcutBind& bind);
    [[nodiscard]] bool requestGlobalShortcutEdit(GlobalShortcutEdit edit);
    void cancelGlobalShortcuts(uint64_t id);

    // Asks before ending the session.
    void confirmSessionQuit();
    void confirmScreenCastDynamic();
    void confirmInputEmulation();
    void confirmInputCapture(bool remember = false);
    void confirmGlobalShortcuts();
    void failGlobalShortcuts();
    // Denies whatever the visible confirmation asks and hides it.
    void dismissConfirmation();
    // Whether `action` confirms the visible confirmation dialog.
    bool confirmsVisibleDialog(KeybindAction action) const;

    // A non-repeated key press while a confirmation is up. Enter or a matching press action confirms; input capture
    // also offers R to remember approval. Returns true when the press is consumed. Modifier-only presses are never
    // consumed.
    bool handleKeyPress(
        std::span<const uint32_t> keysyms, uint32_t rawKeysym, uint32_t modifiers, bool modifierOnly, bool freshPress,
        bool fromVirtualKeyboard
    );
    // A global shortcut approval is up: repeated presses must not reach anything.
    bool swallowsKeyRepeat() const;
    // An approval that virtual keyboards must not be able to answer is up.
    bool blocksVirtualKeyboard() const;

  private:
    bool requestScreenCastCommand(ScreenCastCommandKind kind, std::string value, std::string* error);
    void confirmDialog(bool rememberCapture = false);
    QuitConfirm* confirmation() const;
    // The prompt, with input taken back from clients so that it gets the answer.
    QuitConfirm& openConfirmation();

    Server& m_server;
    ScreenCastCommand m_screenCastCommand;
    std::optional<ScreenCastCommand> m_pendingScreenCastCommand;
    bool m_screenCastActive = false;
    bool m_screenCastDynamicConfirmed = false;
    uint64_t m_pendingGlobalShortcutsId = 0;
    std::optional<GlobalShortcutEdit> m_pendingGlobalShortcutEdit;
    uint64_t m_pendingCaptureId = 0;
    uint64_t m_pendingInputId = 0;
    std::string m_pendingInputName;
    std::unordered_set<std::string> m_allowedInputNames;
    std::unordered_set<std::string> m_deniedInputNames;
  };

} // namespace umbriel
