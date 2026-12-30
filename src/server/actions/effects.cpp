#include "output/output.h"
#include "scene/output_effects.h"
#include "server/actions/handlers.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/effect_selections.h"
#include "view/view.h"

#include <expected>
#include <string_view>

namespace umbriel::actions {

  namespace {
    // What an effect action asks for: a preset or pool, empty unless it sets or cycles, and the window or output.
    struct EffectRequest {
      std::string_view name;
      std::string_view target;
    };

    std::expected<EffectRequest, std::string>
    effectRequest(const Keybind& bind, EffectKind kind, EffectSlotAction action) {
      if (action == EffectSlotAction::Set || action == EffectSlotAction::Cycle) {
        if (isViewEffect(kind)) {
          if (const auto* arg = payloadIf<EffectWindowArg>(bind)) {
            return EffectRequest{.name = arg->name, .target = arg->id};
          }
          return std::unexpected(std::string("action carries no window effect selector"));
        }
        if (kind == EffectKind::Screen) {
          if (const auto* arg = payloadIf<EffectScreenArg>(bind)) {
            return EffectRequest{.name = arg->name, .target = arg->output};
          }
          return std::unexpected(std::string("action carries no screen effect selector"));
        }
        if (const auto* arg = payloadIf<EffectCursorArg>(bind)) {
          return EffectRequest{.name = arg->name, .target = {}};
        }
        return std::unexpected(std::string("action carries no cursor effect selector"));
      }
      if (isViewEffect(kind)) {
        if (const auto* arg = payloadIf<WindowIdArg>(bind)) {
          return EffectRequest{.name = {}, .target = arg->id};
        }
        return std::unexpected(std::string("action carries no window target"));
      }
      if (kind == EffectKind::Screen) {
        if (const auto* arg = payloadIf<OutputArg>(bind)) {
          return EffectRequest{.name = {}, .target = arg->output};
        }
        return std::unexpected(std::string("action carries no output target"));
      }
      if (!std::holds_alternative<std::monostate>(bind.payload)) {
        return std::unexpected(std::string("cursor action does not accept a target"));
      }
      return EffectRequest{};
    }

    std::expected<View*, std::string> effectWindow(Server& server, std::string_view id) {
      return server.targets().client(id).and_then([](View* view) {
        return view != nullptr && view->mapped() ? std::expected<View*, std::string>(view)
                                                 : std::unexpected(std::string("no focused window"));
      });
    }
  } // namespace

  bool changeEffect(Server& server, const Keybind& bind, std::string* error, EffectKind kind, EffectSlotAction action) {
    const auto request = effectRequest(bind, kind, action);
    if (!request) {
      return reject(error, request.error());
    }
    EffectSlot* slot = &server.effectSelections().cursorSlot();
    View* view = nullptr;
    if (isViewEffect(kind)) {
      const auto window = effectWindow(server, request->target);
      if (!window) {
        return reject(error, window.error());
      }
      view = *window;
      slot = &view->effectBindings().slot(kind);
    } else if (kind == EffectKind::Screen) {
      const auto output = server.targets().outputOrFocused(request->target);
      if (!output) {
        return reject(error, output.error());
      }
      slot = &(*output)->effects().screenSlot();
    }
    const EffectSlotActionResult result = server.effectSelections().apply(*slot, kind, action, request->name);
    if (result.error) {
      return reject(error, *result.error);
    }
    if (result.changed) {
      // Preparation rebinds and schedules outputs, including static-effect removal.
      server.effects().prepare(server.renderer());
      if (view != nullptr) {
        view->ruleEffects().refreshEffectSelection();
      }
    }
    return true;
  }

} // namespace umbriel::actions
