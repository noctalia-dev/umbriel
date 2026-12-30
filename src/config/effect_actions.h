#pragma once

#include "config/action_args.h"
#include "config/effects.h"
#include "config/keybind.h"

#include <optional>
#include <string>
#include <string_view>

namespace umbriel {

  // Whether the kind steps through a pool instead of selecting a preset or pool.
  bool isEffectCycle(ActionArgKind kind);
  // The payload of an effect kind, or nullopt for a name it refuses: a selection needs one, and a cycle steps through
  // the current pool without one but cannot take "off". `target` is the value of the window or output flag, empty for
  // the focused owner.
  std::optional<KeybindPayload> effectPayload(ActionArgKind kind, std::string name, std::string target);

  // Named action roots only; suppression and current-pool cycle have no named reference.
  struct EffectActionReference {
    std::string_view name;
    EffectKind kind;
    bool poolRequired;
  };
  std::optional<EffectActionReference> effectActionReference(const Keybind& bind);
  // The slot an effect action selects into, or nullopt when the action is not an effect action. `Animation` is not a
  // slot, so no action ever names it.
  std::optional<EffectKind> effectSlotKind(KeybindAction action);

} // namespace umbriel
