#pragma once

#include "input/keyboard_layout.h"

namespace umbriel {

  // The X11 keymap systemd-localed reports (`localectl set-x11-keymap`). Empty when libsystemd cannot be loaded,
  // localed is unreachable, reports no keymap, or reports one libxkbcommon cannot compile.
  XkbNames querySystemKeymap();

} // namespace umbriel
