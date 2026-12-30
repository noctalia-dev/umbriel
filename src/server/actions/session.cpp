#include "config/store.h"
#include "scene/quit_confirm.h"
#include "server/actions/handlers.h"
#include "server/config_reload.h"
#include "server/overlays.h"
#include "server/server.h"

namespace umbriel::actions {

  bool spawn(Server& server, const Keybind& bind, std::string* /*error*/) {
    const auto* arg = payloadIf<SpawnArg>(bind);
    server.launcher().spawn({
        .command = arg != nullptr ? arg->command.c_str() : "",
        .activationToken = true,
        .floating = bind.action == KeybindAction::SpawnFloating,
    });
    return true;
  }

  bool lockSession(Server& server, const Keybind& /*bind*/, std::string* error) { return server.lock().request(error); }

  bool quitSession(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<QuitArg>(bind);
    const bool skip = arg != nullptr && arg->skipConfirmation;
    const QuitConfirm* confirm = server.overlays().confirmation();
    // While locked the dialog would be hidden behind the lock surface, so quit directly; the lock client's own UI is
    // the confirmation there.
    if (!skip && !server.sessionState().hidden() && confirm != nullptr) {
      if (!confirm->visible()) {
        server.permissions().confirmSessionQuit();
        return true;
      }
      if (confirm->kind() != QuitConfirm::Kind::SessionQuit) {
        return reject(error, "another confirmation is active");
      }
    }
    server.runtime().requestExit();
    return true;
  }

  bool reloadConfiguration(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.configReload().apply(reloadConfig());
    return true;
  }

} // namespace umbriel::actions
