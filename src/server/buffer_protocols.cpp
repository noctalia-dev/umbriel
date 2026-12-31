#include "server/buffer_protocols.h"

#include "core/log.h"
#include "server/dmabuf_implicit_barrier.h"
#include "server/syncobj_acquire_barrier.h"
#include "server/syncobj_bufferless_commit.h"
#include "server/syncobj_superseded_release.h"
#include "server/syncobj_unmap_release.h"
#include "wlr.h"

#include <stdexcept>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  BufferProtocols::BufferProtocols(wl_display* display, const wlr_backend* backend, wlr_renderer* renderer) {
    if (!wlr_renderer_init_wl_shm(renderer, display)) {
      throw std::runtime_error("failed to initialize wl_shm");
    }
    const int drmFd = wlr_renderer_get_drm_fd(renderer);
    if (wlr_renderer_get_texture_formats(renderer, WLR_BUFFER_CAP_DMABUF) != nullptr && drmFd >= 0) {
      if (wlr_drm_create(display, renderer) == nullptr) {
        kLog.warn("failed to create legacy wl_drm global");
      }
      m_linuxDmabuf = wlr_linux_dmabuf_v1_create_with_renderer(display, 4, renderer);
      if (m_linuxDmabuf == nullptr) {
        throw std::runtime_error("failed to create linux-dmabuf global");
      }
    }
    m_explicitSync = drmFd >= 0 && renderer->features.timeline && backend->features.timeline;
    if (m_explicitSync) {
      if (wlr_linux_drm_syncobj_manager_v1_create(display, 1, drmFd) == nullptr) {
        throw std::runtime_error("failed to create linux-drm-syncobj manager");
      }
      kLog.info("explicit synchronization enabled");
    }
  }

  BufferProtocols::~BufferProtocols() = default;

  void BufferProtocols::watch(wlr_compositor* compositor) {
    if (m_explicitSync) {
      // First, so later surface hooks see the commit without its sync points.
      m_bufferlessCommit = std::make_unique<SyncobjBufferlessCommit>(compositor);
    }
    m_implicitBarrier = std::make_unique<DmabufImplicitBarrier>(compositor);
    if (m_explicitSync) {
      m_acquireBarrier = std::make_unique<SyncobjAcquireBarrier>(compositor);
      m_unmapRelease = std::make_unique<SyncobjUnmapRelease>(compositor);
      m_supersededRelease = std::make_unique<SyncobjSupersededRelease>(compositor);
    }
  }

} // namespace umbriel
