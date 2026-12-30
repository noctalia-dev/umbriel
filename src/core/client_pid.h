#pragma once

#include <sys/types.h>

struct wlr_surface;

namespace umbriel {

  // The pid of the process owning a surface's Wayland connection, or -1 when the surface has no client or the kernel
  // cannot represent that pid in the compositor's pid namespace.
  pid_t surfaceClientPid(const wlr_surface* surface);

} // namespace umbriel
