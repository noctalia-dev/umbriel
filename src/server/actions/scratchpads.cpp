#include "focus/focus_manager.h"
#include "server/actions/handlers.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/scratchpad.h"

namespace umbriel::actions {

  namespace {
    // Runs `command` with the scratchpad the action names and the output it would show on. The action is consumed when
    // the command did something.
    template <typename Command> bool onPad(Server& server, const Keybind& bind, std::string* error, Command command) {
      const auto name = server.targets().scratchpad(bind);
      if (!name) {
        return decline(error, name.error());
      }
      DesktopOutput* output = server.desktopOutputs().preferred();
      return output != nullptr && command(*server.scratchpadManager(), *name, output);
    }

    // Moves the active workspace's focused window, if it has one.
    bool send(Server& server, ScratchpadManager& pads, std::string_view name, DesktopOutput* output) {
      View* view = server.targets().focusedPlacement(ActionTargets::FocusSource::Workspace);
      return view == nullptr || pads.moveToScratchpad(view, name, output);
    }
  } // namespace

  bool sendToScratchpad(Server& server, const Keybind& bind, std::string* error) {
    return onPad(server, bind, error, [&](ScratchpadManager& pads, std::string_view name, DesktopOutput* output) {
      return send(server, pads, name, output);
    });
  }

  bool restoreFromScratchpad(Server& server, const Keybind& bind, std::string* error) {
    const auto name = server.targets().scratchpad(bind);
    return name ? server.scratchpadManager()->restoreFocused(*name) : decline(error, name.error());
  }

  // Restores the focused window if it is the scratchpad's focused entry, otherwise moves it into the scratchpad.
  bool toggleInScratchpad(Server& server, const Keybind& bind, std::string* error) {
    return onPad(server, bind, error, [&](ScratchpadManager& pads, std::string_view name, DesktopOutput* output) {
      return server.focus().scratchpadWindow() != nullptr && pads.hasFocus(name) ? pads.restoreFocused(name)
                                                                                 : send(server, pads, name, output);
    });
  }

  bool toggleScratchpad(Server& server, const Keybind& bind, std::string* error) {
    return onPad(server, bind, error, [](ScratchpadManager& pads, std::string_view name, DesktopOutput* output) {
      return pads.toggle(name, output);
    });
  }

  bool focusNextInScratchpad(Server& server, const Keybind& bind, std::string* error) {
    const auto name = server.targets().scratchpad(bind);
    return name ? server.scratchpadManager()->focusNext(*name) : decline(error, name.error());
  }

  bool showScratchpadWindow(Server& server, const Keybind& bind, std::string* error, int step) {
    return onPad(server, bind, error, [step](ScratchpadManager& pads, std::string_view name, DesktopOutput* output) {
      return pads.showStep(name, step, output);
    });
  }

  bool cycleScratchpadWindow(Server& server, const Keybind& bind, std::string* error, int step) {
    return onPad(server, bind, error, [&](ScratchpadManager& pads, std::string_view name, DesktopOutput* output) {
      return pads.cycle(name, step, output, server.focus().seatWindow());
    });
  }

} // namespace umbriel::actions
