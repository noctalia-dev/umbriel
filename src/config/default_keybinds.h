#pragma once

#include "config/keybind.h"

#include <vector>

namespace umbriel {

  // The binds used when no config file supplies any.
  std::vector<Keybind> defaultKeybinds();

} // namespace umbriel
