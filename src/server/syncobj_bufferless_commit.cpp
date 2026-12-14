#include "server/syncobj_bufferless_commit.h"

#include "core/log.h"
#include "wlr.h"

#include <cstdint>
#include <sys/types.h>

namespace umbriel {

  namespace {

    constexpr Logger kLog("syncobj");

    struct SurfaceWatch {
      wlr_surface* surface = nullptr;
      bool logged = false;
      wl_listener clientCommit{};
      wl_listener destroy{};
    };

    void onClientCommit(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, clientCommit);
      wlr_surface* surface = watch->surface;
      if ((surface->pending.committed & WLR_SURFACE_STATE_BUFFER) != 0 && surface->pending.buffer != nullptr) {
        return;
      }
      wlr_drm_syncobj_timeline* acquireTimeline = nullptr;
      uint64_t acquirePoint = 0;
      wlr_drm_syncobj_timeline* releaseTimeline = nullptr;
      uint64_t releasePoint = 0;
      if (!umbrielfx_linux_drm_syncobj_take_pending_points(
              surface, &acquireTimeline, &acquirePoint, &releaseTimeline, &releasePoint
          )) {
        return;
      }
      wlr_drm_syncobj_timeline_unref(acquireTimeline);
      wlr_drm_syncobj_timeline_unref(releaseTimeline);
      if (!watch->logged) {
        watch->logged = true;
        pid_t pid = 0;
        wl_client_get_credentials(wl_resource_get_client(surface->resource), &pid, nullptr, nullptr);
        kLog.info(
            "ignored explicit-sync points on a commit without a buffer (pid {}); further ones on this surface are "
            "ignored silently",
            pid
        );
      }
    }

    void onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      wl_list_remove(&watch->clientCommit.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

  } // namespace

  SyncobjBufferlessCommit::SyncobjBufferlessCommit(wlr_compositor* compositor) {
    m_newSurface.notify = onNewSurface;
    wl_signal_add(&compositor->events.new_surface, &m_newSurface);
  }

  SyncobjBufferlessCommit::~SyncobjBufferlessCommit() { wl_list_remove(&m_newSurface.link); }

  void SyncobjBufferlessCommit::onNewSurface(wl_listener* /*listener*/, void* data) {
    // Added before linux-drm-syncobj adds its own client_commit listener, so this one runs first.
    auto* watch = new SurfaceWatch();
    watch->surface = static_cast<wlr_surface*>(data);
    watch->clientCommit.notify = onClientCommit;
    wl_signal_add(&watch->surface->events.client_commit, &watch->clientCommit);
    watch->destroy.notify = onSurfaceDestroy;
    wl_signal_add(&watch->surface->events.destroy, &watch->destroy);
  }

} // namespace umbriel
