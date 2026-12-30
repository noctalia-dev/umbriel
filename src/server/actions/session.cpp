#include "config/store.h"
#include "server/actions/handlers.h"
#include "server/config_reload.h"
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
    return server.permissions().requestSessionQuit(skip) || reject(error, "another confirmation is active");
  }

  bool reloadConfiguration(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.configReload().apply(reloadConfig());
    return true;
  }

} // namespace umbriel::actions
