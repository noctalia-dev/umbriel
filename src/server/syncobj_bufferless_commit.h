#pragma once

#include <wayland-server-core.h>

struct wlr_compositor;

namespace umbriel {

  // Moves linux-drm-syncobj points from a commit without a buffer, which wlroots rejects, to the next commit with one.
  // An unused release point is never signalled: the compositor cannot tell when another import shares its syncobj,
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
