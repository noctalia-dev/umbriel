#include "input/cursor.h"
#include "input/keyboards.h"
#include "server/actions/handlers.h"
#include "server/server.h"

namespace umbriel::actions {

  bool hideCursor(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.cursor()->image().hide();
    return true;
  }

  bool showCursor(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.cursor()->noteActivity();
    return true;
  }

  bool nextKeyboardLayout(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    return server.keyboards().cycleLayout();
  }

  bool setKeyboardLayout(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<IndexArg>(bind);
    if (arg == nullptr) {
      return reject(error, "keyboard layout index is required");
    }
    return server.keyboards().setLayoutByIndex(arg->index)
        || reject(error, "no keyboard layout at index " + std::to_string(arg->index));
  }

  bool toggleShortcutsInhibit(Server& server, const Keybind& /*bind*/, std::string* error) {
    return server.shortcutsInhibitors().toggle()
        || reject(error, "keyboard shortcuts inhibition requires an unlocked focused surface");
  }

  bool changeSubmap(Server& server, const Keybind& bind, std::string* /*error*/) {
    const auto* arg = payloadIf<SubmapArg>(bind);
    if (arg == nullptr) {
      return false;
    }
    if (!isSubmapReset(*arg)) {
      server.bindings().pushSubmap(arg->name);
      return true;
    }
    if (!server.bindings().inSubmap()) {
      return false;
    }
    server.bindings().popSubmap();
    return true;
  }

  bool toggleDwellClick(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.cursor()->dwell().toggleEnabled();
    return true;
  }

  bool setDwellClickMode(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<DwellClickModeArg>(bind);
    if (arg == nullptr) {
      return reject(error, "dwell click mode is required");
    }
    server.cursor()->dwell().setMode(arg->mode);
    return true;
  }

  bool toggleDwellClickLock(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.cursor()->dwell().toggleLock();
    return true;
  }

  bool cancelDwellClickDrag(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    server.cursor()->dwell().cancelDrag();
    return true;
  }

  // Cursor owns the motion and release portion of this press-triggered action.
  bool startPointerDrag(Server& /*server*/, const Keybind& bind, std::string* error) {
    return bind.mouseButton != 0 || decline(error, "a drag action requires a mouse-button binding");
  }

} // namespace umbriel::actions
