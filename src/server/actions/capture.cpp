#include "output/output.h"
#include "server/actions/handlers.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/view.h"

namespace umbriel::actions {

  bool takeScreenshot(Server& server, const Keybind& bind, std::string* error) {
    return server.screenshots().take(bind, error);
  }

  bool clearScreenCast(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.permissions().clearScreenCastTarget();
    return true;
  }

  bool castWindow(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<WindowIdArg>(bind);
    const auto target = server.targets().client(arg != nullptr ? arg->id : std::string_view{});
    if (!target) {
      return reject(error, target.error());
    }
    if (*target == nullptr) {
      return reject(error, "no focused window");
    }
    if ((*target)->extForeignIdentifier() == nullptr) {
      return reject(error, "window has no capture identifier");
    }
    return server.permissions().setScreenCastWindow(**target, error);
  }

  bool castOutput(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<OutputArg>(bind);
    const std::string requested = arg != nullptr ? arg->output : std::string{};
    // A disabled output has no picture to cast.
    DesktopOutput* output =
        requested.empty() ? server.desktopOutputs().preferred() : server.desktopOutputs().named(requested);
    if (output == nullptr) {
      return reject(error, requested.empty() ? "no focused output" : "unknown output: " + requested);
    }
    return server.permissions().setScreenCastOutput(*Output::from(output), error);
  }

  bool castFocusedWindow(Server& server, const Keybind& /*bind*/, std::string* error) {
    return server.permissions().followScreenCastWindow(error);
  }

  bool castFocusedOutput(Server& server, const Keybind& /*bind*/, std::string* error) {
    return server.permissions().followScreenCastOutput(error);
  }

  bool stopFollowingScreenCast(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.permissions().stopFollowingScreenCast();
    return true;
  }

} // namespace umbriel::actions
