#pragma once

#include "core/session_context.h"
#include "server/permission_prompt.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#if UMBRIEL_HAS_XWAYLAND
#include <unordered_set>
#endif

namespace umbriel {
  class Bindings;
  class DesktopOutput;
#if UMBRIEL_HAS_XWAYLAND
  class EisInput;
#endif
  class GlobalShortcuts;
  class InputCapture;
  class View;
  enum class KeybindAction;

  struct ScreenCastCommand {
    ScreenCastCommandKind kind = ScreenCastCommandKind::Clear;
    std::string value;
    uint64_t serial = 0;
  };

  // Owns permission prompts: quitting, the dynamic screen cast target, input emulation, input capture, and global
  // shortcut approvals. Decides which may be asked now, what the confirmation dialog means for each, and which key
  // presses answer it.
  class Permissions {
  public:
    // Whose requests need the user's approval.
    struct Requesters {
#if UMBRIEL_HAS_XWAYLAND
      EisInput& emulation;
#endif
      InputCapture& capture;
      GlobalShortcuts& shortcuts;
    };

    Permissions(
        SessionContext session, QuitConfirm& dialog, const Bindings& bindings, Requesters requesters,
        std::function<void()> endSession
    );

    Permissions(const Permissions&) = delete;
    Permissions& operator=(const Permissions&) = delete;

    const ScreenCastCommand& screenCastCommand() const { return m_screenCastCommand; }
    void setScreenCastActive(bool active);
    void clearScreenCastTarget() { overrideScreenCast(ScreenCastCommandKind::Clear); }
    bool setScreenCastOutput(const DesktopOutput& output, std::string* error = nullptr);
    bool setScreenCastWindow(const View& view, std::string* error = nullptr);
    bool followScreenCastWindow(std::string* error = nullptr);
    bool followScreenCastOutput(std::string* error = nullptr);
    void stopFollowingScreenCast() { overrideScreenCast(ScreenCastCommandKind::FollowStop); }

    // Ends the session once confirmed: the first request asks, a second one answers. `skipConfirmation` ends it at
    // once. False with the reason in `error` while the dialog asks something else, or when it cannot be shown.
    [[nodiscard]] bool requestSessionQuit(bool skipConfirmation, std::string* error = nullptr);
    [[nodiscard]] bool requestGlobalShortcutEdit(GlobalShortcutEdit edit);

    // A client asks for approval, which its requester hears about, or takes the request back.
#if UMBRIEL_HAS_XWAYLAND
    void requestInputEmulation(uint64_t id, std::string_view name);
    void cancelInputEmulation(uint64_t id);
#endif
    void requestInputCapture(uint64_t id, std::string_view name, uint32_t persistMode);
    void cancelInputCapture(uint64_t id);
    void requestGlobalShortcuts(uint64_t id, std::string_view application, const GlobalShortcutBind& bind);
    void cancelGlobalShortcuts(uint64_t id);

    // Stops global shortcuts, and the approval of new ones.
    void suspendGlobalShortcuts();
    // The desktop is going away: stops sharing input with clients, and the prompts about it.
    void suspendInputSharing();
    // The session was hidden, or shown again. Hiding denies whatever is asked.
    void setSessionHidden(bool hidden);

    // A pointer press while the dialog is up.
    void handlePointerPress();
    // The dialog no longer fits any output. What cannot be seen cannot be approved.
    void handleDialogLost();
    // Whether `action` confirms the visible confirmation dialog.
    bool confirmsVisibleDialog(KeybindAction action) const;
    // The dialog asks on behalf of a client.
    bool approvalPending() const { return m_prompt && !std::holds_alternative<SessionQuitPrompt>(*m_prompt); }

    // A non-repeated key press while a confirmation is up. Enter or a matching press action confirms; input capture
    // also offers R to remember approval. Returns true when the press is consumed. Modifier-only presses are never
    // consumed.
    bool handleKeyPress(
        std::span<const uint32_t> keysyms, uint32_t rawKeysym, uint32_t modifiers, bool modifierOnly, bool freshPress,
        bool fromVirtualKeyboard
    );
    // A global shortcut approval is up: repeated presses must not reach anything.
    bool swallowsKeyRepeat() const { return shortcutsPending(); }
    // An approval that virtual keyboards must not be able to answer is up.
    bool blocksVirtualKeyboard() const { return asks<InputCapturePrompt>() || shortcutsPending(); }

  private:
    // Why a prompt ends without approval: the user said no, or it can no longer be asked.
    enum class Refusal : uint8_t { Denied, Unavailable };

    bool requestScreenCastCommand(ScreenCastCommandKind kind, std::string value, std::string* error);
    void overrideScreenCast(ScreenCastCommandKind kind);
    void publishScreenCast(ScreenCastCommandKind kind, std::string value);

    template <typename T> bool asks() const { return m_prompt && std::holds_alternative<T>(*m_prompt); }
    // The prompt a client's request `id` opened.
    template <typename T> bool asksFor(uint64_t id) const { return asks<T>() && std::get<T>(*m_prompt).id == id; }
    bool shortcutsPending() const { return asks<ShortcutSessionPrompt>() || asks<ShortcutEditPrompt>(); }
    // Requests about the user's own input need the desktop on screen and that input here.
    bool inputPromptAllowed() const;

    // Show the dialog for `prompt`. False when it cannot be drawn, which refuses the prompt.
    template <typename T> [[nodiscard]] bool ask(T prompt);
    bool askShortcuts(
        PermissionPrompt prompt, std::string_view application, std::span<const GlobalShortcutRegistration> shortcuts,
        bool editing
    );
    void takeInputBack();
    // Takes the dialog down and returns what it asked.
    PermissionPrompt closePrompt();
    void refuse(Refusal refusal);

    void confirm(bool rememberCapture = false);
#if UMBRIEL_HAS_XWAYLAND
    void confirmInputEmulation();
#endif
    void confirmInputCapture(bool remember);
    void confirmGlobalShortcuts();

    SessionContext m_session;
    QuitConfirm& m_dialog;
    const Bindings& m_bindings;
#if UMBRIEL_HAS_XWAYLAND
    EisInput& m_emulation;
#endif
    InputCapture& m_capture;
    GlobalShortcuts& m_shortcuts;
    std::function<void()> m_endSession;
    // Set exactly while the dialog is up.
    std::optional<PermissionPrompt> m_prompt;
    ScreenCastCommand m_screenCastCommand;
    bool m_screenCastActive = false;
    bool m_screenCastDynamicConfirmed = false;
#if UMBRIEL_HAS_XWAYLAND
    std::unordered_set<std::string> m_allowedApplications;
    std::unordered_set<std::string> m_deniedApplications;
#endif
  };

} // namespace umbriel
