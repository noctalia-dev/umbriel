#pragma once

#include <wayland-server-core.h>

namespace umbriel {

  // Removes a listener that may never have been added, or was already removed.
  inline void removeListener(wl_listener& listener) {
    if (listener.link.next != nullptr) {
      wl_list_remove(&listener.link);
      listener.link = {};
    }
  }

} // namespace umbriel
