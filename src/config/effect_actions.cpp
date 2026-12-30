#include "config/effect_actions.h"

#include "config/action_specs.h"

#include <utility>

namespace umbriel {

  bool isEffectCycle(ActionArgKind kind) {
    return kind == ActionArgKind::WindowEffectCycle
        || kind == ActionArgKind::ScreenEffectCycle
        || kind == ActionArgKind::CursorEffectCycle;
  }

  std::optional<KeybindPayload> effectPayload(ActionArgKind kind, std::string name, std::string target) {
    if (isEffectCycle(kind) ? name == kEffectOff : name.empty()) {
      return std::nullopt;
    }
    switch (kind) {
    case ActionArgKind::WindowEffectSet:
    case ActionArgKind::WindowEffectCycle:
      return EffectWindowArg{.name = std::move(name), .id = std::move(target)};
    case ActionArgKind::ScreenEffectSet:
    case ActionArgKind::ScreenEffectCycle:
      return EffectScreenArg{.name = std::move(name), .output = std::move(target)};
    case ActionArgKind::CursorEffectSet:
    case ActionArgKind::CursorEffectCycle:
      return EffectCursorArg{.name = std::move(name)};
    default:
      return std::nullopt;
    }
  }

  std::optional<EffectKind> effectSlotKind(KeybindAction action) {
    switch (action) {
    case KeybindAction::EffectBackdropSet:
    case KeybindAction::EffectBackdropCycle:
      return EffectKind::Backdrop;
    case KeybindAction::EffectWindowSet:
    case KeybindAction::EffectWindowCycle:
      return EffectKind::Window;
    case KeybindAction::EffectBorderSet:
    case KeybindAction::EffectBorderCycle:
      return EffectKind::Border;
    case KeybindAction::EffectScreenSet:
    case KeybindAction::EffectScreenCycle:
      return EffectKind::Screen;
    case KeybindAction::EffectCursorSet:
    case KeybindAction::EffectCursorCycle:
      return EffectKind::Cursor;
    default:
      return std::nullopt;
    }
  }

  std::optional<EffectActionReference> effectActionReference(const Keybind& bind) {
    const std::optional<EffectKind> kind = effectSlotKind(bind.action);
    if (!kind) {
      return std::nullopt;
    }
    std::string_view name;
    if (const auto* window = payloadIf<EffectWindowArg>(bind)) {
      name = window->name;
    } else if (const auto* screen = payloadIf<EffectScreenArg>(bind)) {
      name = screen->name;
    } else if (const auto* cursor = payloadIf<EffectCursorArg>(bind)) {
      name = cursor->name;
    }
    if (name.empty() || name == kEffectOff) {
      return std::nullopt;
    }
    return EffectActionReference{
        .name = name, .kind = *kind, .poolRequired = isEffectCycle(findActionSpec(bind.action)->argKind)
    };
  }

} // namespace umbriel
