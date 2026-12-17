#pragma once

#include <wayland-server-core.h>

struct wlr_compositor;

namespace umbriel {

  // Drops linux-drm-syncobj points from a commit without a buffer, which wlroots rejects by disconnecting the client.
  // The dropped release point is never signalled: the compositor cannot tell when another import shares its syncobj,
  // so signalling it could complete a point still in use.
  class SyncobjBufferlessCommit {
  public:
    explicit SyncobjBufferlessCommit(wlr_compositor* compositor);
    ~SyncobjBufferlessCommit();

    SyncobjBufferlessCommit(const SyncobjBufferlessCommit&) = delete;
    SyncobjBufferlessCommit& operator=(const SyncobjBufferlessCommit&) = delete;

  private:
    static void onNewSurface(wl_listener* listener, void* data);

    wl_listener m_newSurface{};
  };

} // namespace umbriel
