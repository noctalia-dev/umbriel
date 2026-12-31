#pragma once

#include "input/global_shortcuts.h"
#include "scene/quit_confirm.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

namespace umbriel {

  enum class ScreenCastCommandKind : uint8_t {
    Clear,
    SetOutput,
    SetWindow,
    FollowWindow,
    FollowOutput,
    FollowStop,
  };

  // What the confirmation dialog asks, with what the answer acts on. The ids are those of the requesting endpoint.
  struct SessionQuitPrompt {};
  struct ScreenCastPrompt {
    ScreenCastCommandKind kind = ScreenCastCommandKind::Clear;
    std::string value;
  };
#if UMBRIEL_HAS_XWAYLAND
  struct InputEmulationPrompt {
    uint64_t id = 0;
    std::string application;
  };
#endif
  struct InputCapturePrompt {
    uint64_t id = 0;
    std::string application;
    uint32_t persistMode = 0;

    bool canRemember() const { return persistMode == 1 || persistMode == 2; }
  };
  struct ShortcutSessionPrompt {
    uint64_t id = 0;
  };
  struct ShortcutEditPrompt {
    GlobalShortcutEdit edit;
  };
  using PermissionPrompt = std::variant<
      SessionQuitPrompt, ScreenCastPrompt,
#if UMBRIEL_HAS_XWAYLAND
      InputEmulationPrompt,
#endif
      InputCapturePrompt, ShortcutSessionPrompt, ShortcutEditPrompt>;

  // A client-supplied application name as shown and logged: anything but printable ASCII is replaced.
  std::string printableApplication(std::string_view name);

  QuitConfirm::Question question(const SessionQuitPrompt& prompt);
  QuitConfirm::Question question(const ScreenCastPrompt& prompt);
#if UMBRIEL_HAS_XWAYLAND
  QuitConfirm::Question question(const InputEmulationPrompt& prompt);
#endif
  QuitConfirm::Question question(const InputCapturePrompt& prompt);

} // namespace umbriel
