#pragma once

#include <memory>

struct wl_display;
struct wlr_backend;
struct wlr_compositor;
struct wlr_linux_dmabuf_v1;
struct wlr_renderer;

namespace umbriel {

  class DmabufImplicitBarrier;
  class SyncobjAcquireBarrier;
  class SyncobjBufferlessCommit;
  class SyncobjSupersededRelease;
  class SyncobjUnmapRelease;

  // The globals clients share buffers through, and the barriers that keep a commit from being drawn before its buffer
  // is ready.
  class BufferProtocols {
  public:
    // Throws std::runtime_error when a global clients rely on cannot be created.
    BufferProtocols(wl_display* display, const wlr_backend* backend, wlr_renderer* renderer);
    ~BufferProtocols();

    BufferProtocols(const BufferProtocols&) = delete;
    BufferProtocols& operator=(const BufferProtocols&) = delete;

    // Watches the surfaces of `compositor`. Before anything else listens for new surfaces.
    void watch(wlr_compositor* compositor);
    // Null when the renderer cannot import dmabufs.
    wlr_linux_dmabuf_v1* linuxDmabuf() const { return m_linuxDmabuf; }

  private:
    wlr_linux_dmabuf_v1* m_linuxDmabuf = nullptr;
    bool m_explicitSync = false;
    std::unique_ptr<SyncobjBufferlessCommit> m_bufferlessCommit;
    std::unique_ptr<SyncobjSupersededRelease> m_supersededRelease;
    std::unique_ptr<SyncobjUnmapRelease> m_unmapRelease;
    std::unique_ptr<SyncobjAcquireBarrier> m_acquireBarrier;
    std::unique_ptr<DmabufImplicitBarrier> m_implicitBarrier;
  };

} // namespace umbriel
