#include "server/syncobj_bufferless_commit.h"

#include "core/log.h"
#include "wlr.h"

#include <cstdint>
#include <memory>
#include <sys/types.h>
#include <utility>

namespace umbriel {

  namespace {

    constexpr Logger kLog("syncobj");

    struct TimelineDeleter {
      void operator()(wlr_drm_syncobj_timeline* timeline) const { wlr_drm_syncobj_timeline_unref(timeline); }
    };

    struct HeldPoint {
      std::unique_ptr<wlr_drm_syncobj_timeline, TimelineDeleter> timeline;
      uint64_t point = 0;
    };

    struct SurfaceWatch {
      wlr_surface* surface = nullptr;
      HeldPoint acquire;
      HeldPoint release;
      bool loggedHold = false;
      bool loggedUse = false;
      wl_listener clientCommit{};
      wl_listener destroy{};
    };

    pid_t clientPid(const wlr_surface* surface) {
      pid_t pid = 0;
      wl_client_get_credentials(wl_resource_get_client(surface->resource), &pid, nullptr, nullptr);
      return pid;
    }

    void useHeldPoints(SurfaceWatch* watch) {
      const HeldPoint acquire = std::exchange(watch->acquire, {});
      const HeldPoint release = std::exchange(watch->release, {});
      if (acquire.timeline == nullptr && release.timeline == nullptr) {
        return;
      }
      if (umbrielfx_linux_drm_syncobj_fill_pending_points(
              watch->surface, acquire.timeline.get(), acquire.point, release.timeline.get(), release.point
          )
          && !watch->loggedUse) {
        watch->loggedUse = true;
        kLog.info(
            "used held explicit-sync points for a buffer without its own (pid {}); further ones on this surface are "
            "used silently",
            clientPid(watch->surface)
        );
      }
    }

    void onClientCommit(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, clientCommit);
      wlr_surface* surface = watch->surface;
      if ((surface->pending.committed & WLR_SURFACE_STATE_BUFFER) != 0 && surface->pending.buffer != nullptr) {
        useHeldPoints(watch);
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
      if (acquireTimeline != nullptr) {
        watch->acquire.timeline.reset(acquireTimeline);
        watch->acquire.point = acquirePoint;
      }
      if (releaseTimeline != nullptr) {
        watch->release.timeline.reset(releaseTimeline);
        watch->release.point = releasePoint;
      }
      if (!watch->loggedHold) {
        watch->loggedHold = true;
        kLog.info(
            "held explicit-sync points from a commit without a buffer (pid {}); further ones on this surface are held "
            "silently",
            clientPid(surface)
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
