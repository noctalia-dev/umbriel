#pragma once

#include "server/ipc/reply.h"

#include <cstdint>

namespace umbriel {

  class GlobalShortcuts;
  class InputCapture;
  class Permissions;

  // What applications were allowed to do, and taking it back. The owner is null when its protocol is unavailable.

  nlohmann::json globalShortcutsList(const GlobalShortcuts& shortcuts);
  nlohmann::json globalShortcutsRevoke(GlobalShortcuts& shortcuts, IpcArgs args);
  // Opens the review the user confirms; nothing changes before that.
  nlohmann::json
  globalShortcutsEdit(GlobalShortcuts& shortcuts, Permissions& permissions, uint32_t modKey, IpcArgs args);
  nlohmann::json inputCapturePermissions(InputCapture& capture);
  nlohmann::json inputCaptureRevoke(InputCapture& capture, IpcArgs args);

} // namespace umbriel
