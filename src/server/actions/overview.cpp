#include "overview/overview.h"

#include "scene/cheatsheet.h"
#include "server/actions/handlers.h"
#include "server/overlays.h"
#include "server/server.h"

namespace umbriel::actions {

  namespace {
    bool wantsSpread(const Keybind& bind) {
      const auto* mode = payloadIf<OverviewModeArg>(bind);
      return mode != nullptr && mode->spread;
    }

    // Runs `command` on the cheatsheet, which exists once startup finished.
    bool onCheatsheet(Server& server, void (Cheatsheet::*command)()) {
      if (Cheatsheet* sheet = server.overlays().cheatsheet()) {
        (sheet->*command)();
      }
      return true;
    }
  } // namespace

  bool toggleOverview(Server& server, const Keybind& bind, std::string* /*error*/) {
    server.overview()->toggle(wantsSpread(bind));
    return true;
  }

  bool openOverview(Server& server, const Keybind& bind, std::string* /*error*/) {
    server.overview()->open(wantsSpread(bind));
    return true;
  }

  bool closeOverview(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.overview()->close();
    return true;
  }

  bool runSwitcher(Server& server, const Keybind& bind, std::string* /*error*/) {
    const auto* arg = payloadIf<WindowSwitcherArg>(bind);
    server.overview()->switcher().cycle(
        arg != nullptr && arg->reverse, bind.action == KeybindAction::WindowSwitcherHold, server.bindings().modifiers(),
        arg == nullptr ? std::string_view{} : std::string_view{arg->scope},
        bind.action == KeybindAction::WindowSwitcherOpen
    );
    return true;
  }

  bool closeSwitcher(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.overview()->switcher().cancel();
    return true;
  }

  bool toggleCheatsheet(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    return onCheatsheet(server, &Cheatsheet::toggle);
  }

  bool openCheatsheet(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    return onCheatsheet(server, &Cheatsheet::show);
  }

  bool closeCheatsheet(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    return onCheatsheet(server, &Cheatsheet::hide);
  }

} // namespace umbriel::actions
