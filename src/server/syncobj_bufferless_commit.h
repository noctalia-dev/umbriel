#pragma once

#include <memory>
#include <wayland-server-core.h>

struct wlr_compositor;

namespace umbriel {

  struct SyncobjBufferlessRegistry;

  // Drops linux-drm-syncobj points from a commit without a buffer, which wlroots rejects by disconnecting the client,
  // and signals the dropped release point once no committed point at or below it on that timeline, and no acquire point
  // of a buffer the client committed before it, is pending.
  class SyncobjBufferlessCommit {
  public:
    explicit SyncobjBufferlessCommit(wlr_compositor* compositor);
    ~SyncobjBufferlessCommit();

    SyncobjBufferlessCommit(const SyncobjBufferlessCommit&) = delete;
    SyncobjBufferlessCommit& operator=(const SyncobjBufferlessCommit&) = delete;

  private:
    static void onNewSurface(wl_listener* listener, void* data);

    wl_listener m_newSurface{};
    std::unique_ptr<SyncobjBufferlessRegistry> m_registry;
  };

} // namespace umbriel
