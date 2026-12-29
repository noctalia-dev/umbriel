#include "server/syncobj_acquire_barrier.h"

#include "output/scanout_surface.h"
#include "server/syncobj_superseded_release.h"
#include "wlr.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>
#include <xf86drm.h>

namespace umbriel {

  namespace {

    struct SurfaceWatch;

    struct TimelineDeleter {
      void operator()(wlr_drm_syncobj_timeline* timeline) const { wlr_drm_syncobj_timeline_unref(timeline); }
    };

    struct AcquireLock {
      wlr_drm_syncobj_timeline_waiter waiter{};
      SurfaceWatch* watch = nullptr;
      uint32_t seq = 0;
      bool waitsForSelf = false;
    };

    struct SurfaceWatch {
      wlr_surface* surface = nullptr;
      wl_event_loop* loop = nullptr;
      std::vector<AcquireLock*> locks;
      std::unique_ptr<wlr_drm_syncobj_timeline, TimelineDeleter> previous;
      uint64_t previousPoint = 0;
      wl_listener clientCommit{};
      wl_listener destroy{};
    };

    void onAcquireSignalled(wlr_drm_syncobj_timeline_waiter* waiter) {
      AcquireLock* lock;
      lock = wl_container_of(waiter, lock, waiter);
      SurfaceWatch* watch = lock->watch;
      wlr_drm_syncobj_timeline_waiter_finish(&lock->waiter);
      std::erase(watch->locks, lock);
      const uint32_t seq = lock->seq;
      delete lock;
      SyncobjSupersededRelease::scheduleAfterUnlock(watch->surface);
      // May apply the cached state, and with it every later one no other lock holds back.
      wlr_surface_unlock_cached(watch->surface, seq);
    }

    void onClientCommit(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, clientCommit);
      wlr_surface* surface = watch->surface;
      if ((surface->pending.committed & WLR_SURFACE_STATE_BUFFER) == 0) {
        return;
      }
      uint64_t point = 0;
      auto* timeline = surface->pending.buffer != nullptr
          ? umbrielfx_linux_drm_syncobj_state_acquire_point(surface, &surface->pending, &point)
          : nullptr;
      if (timeline == nullptr) {
        watch->previous.reset();
        return;
      }

      // Use submission order, not surface->current: several commits can already be cached. Keep the
      // incoming point even when waiting on it, so switching into scanout never skips a dependency.
      auto previous = std::move(watch->previous);
      watch->previous.reset(wlr_drm_syncobj_timeline_ref(timeline));
      const uint64_t previousPoint = std::exchange(watch->previousPoint, point);
      // Mailbox clients can request callbacks intermittently. Switching from a current-buffer wait
      // to a predecessor wait mid-queue would unlock two commits on the same fence, dropping the first.
      const bool canPipeline = watch->locks.empty() ? wl_list_empty(&surface->pending.frame_callback_list)
                                                    : !watch->locks.back()->waitsForSelf;
      const bool pipeline = canPipeline && ScanoutSurface::active(surface);
      if (pipeline) {
        // KMS still waits on the incoming fence. Don't let a third unfinished frame replace the
        // second while the first is flipping. wlroots handles materialization of the incoming point.
        timeline = previous.get();
        point = previousPoint;
        if (timeline == nullptr) {
          return;
        }
      }
      // WAIT_FOR_SUBMIT reports a point that has not materialized yet as unsignalled instead of failing.
      bool signalled = false;
      if (!wlr_drm_syncobj_timeline_check(timeline, point, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, &signalled)
          || signalled) {
        return;
      }
      auto* lock = new AcquireLock();
      lock->watch = watch;
      lock->waitsForSelf = !pipeline;
      // No flags: wait for the point to signal, not just to materialize.
      if (!wlr_drm_syncobj_timeline_waiter_init(&lock->waiter, timeline, point, 0, watch->loop, onAcquireSignalled)) {
        delete lock;
        return;
      }
      lock->seq = wlr_surface_lock_pending(surface);
      watch->locks.push_back(lock);
    }

    void onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      // Release the locks the way wlroots' own acquire wait does when the surface goes away.
      for (AcquireLock* lock : watch->locks) {
        wlr_drm_syncobj_timeline_waiter_finish(&lock->waiter);
        wlr_surface_unlock_cached(watch->surface, lock->seq);
        delete lock;
      }
      wl_list_remove(&watch->clientCommit.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

  } // namespace

  bool SyncobjAcquireBarrier::holds(wlr_surface* surface, uint32_t seq) {
    wl_listener* listener = wl_signal_get(&surface->events.client_commit, onClientCommit);
    if (listener == nullptr) {
      return false;
    }
    SurfaceWatch* watch;
    watch = wl_container_of(listener, watch, clientCommit);
    return std::ranges::any_of(watch->locks, [seq](const AcquireLock* lock) { return lock->seq == seq; });
  }

  SyncobjAcquireBarrier::SyncobjAcquireBarrier(wlr_compositor* compositor) {
    m_newSurface.notify = onNewSurface;
    wl_signal_add(&compositor->events.new_surface, &m_newSurface);
  }

  SyncobjAcquireBarrier::~SyncobjAcquireBarrier() { wl_list_remove(&m_newSurface.link); }

  void SyncobjAcquireBarrier::onNewSurface(wl_listener* /*listener*/, void* data) {
    auto* watch = new SurfaceWatch();
    watch->surface = static_cast<wlr_surface*>(data);
    watch->loop = wl_display_get_event_loop(wl_client_get_display(wl_resource_get_client(watch->surface->resource)));
    watch->clientCommit.notify = onClientCommit;
    wl_signal_add(&watch->surface->events.client_commit, &watch->clientCommit);
    watch->destroy.notify = onSurfaceDestroy;
    wl_signal_add(&watch->surface->events.destroy, &watch->destroy);
  }

} // namespace umbriel
