#include "server/syncobj_bufferless_commit.h"

#include "core/log.h"
#include "wlr.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <sys/types.h>
#include <unordered_map>
#include <vector>
#include <xf86drm.h>

namespace umbriel {

  namespace {

    constexpr Logger kLog("syncobj");

    struct DeferredRelease {
      SyncobjBufferlessRegistry* registry = nullptr;
      wl_event_loop* loop = nullptr;
      wlr_drm_syncobj_timeline* timeline = nullptr;
      uint64_t point = 0;
      std::optional<uint64_t> acquirePoint;
      wlr_drm_syncobj_timeline_waiter waiter{};
    };

  } // namespace

  // Shared by every surface, since clients can use one timeline for several surfaces.
  struct SyncobjBufferlessRegistry {
    std::unordered_map<wlr_drm_syncobj_timeline*, std::vector<uint64_t>> committedPoints;
    std::vector<DeferredRelease*> deferred;
  };

  namespace {

    struct SurfaceWatch {
      wlr_surface* surface = nullptr;
      SyncobjBufferlessRegistry* registry = nullptr;
      wl_event_loop* loop = nullptr;
      bool logged = false;
      wl_listener clientCommit{};
      wl_listener destroy{};
    };

    bool pointSignalled(wlr_drm_syncobj_timeline* timeline, uint64_t point) {
      bool signalled = false;
      return wlr_drm_syncobj_timeline_check(timeline, point, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, &signalled)
          && signalled;
    }

    using CommittedPoints = std::unordered_map<wlr_drm_syncobj_timeline*, std::vector<uint64_t>>;

    CommittedPoints::iterator prune(CommittedPoints& points, CommittedPoints::iterator it) {
      wlr_drm_syncobj_timeline* timeline = it->first;
      std::erase_if(it->second, [timeline](uint64_t point) { return pointSignalled(timeline, point); });
      if (!it->second.empty()) {
        return std::next(it);
      }
      wlr_drm_syncobj_timeline_unref(timeline);
      return points.erase(it);
    }

    void pruneTimeline(SyncobjBufferlessRegistry& registry, wlr_drm_syncobj_timeline* timeline) {
      const auto it = registry.committedPoints.find(timeline);
      if (it != registry.committedPoints.end()) {
        prune(registry.committedPoints, it);
      }
    }

    void pruneAll(SyncobjBufferlessRegistry& registry) {
      for (auto it = registry.committedPoints.begin(); it != registry.committedPoints.end();) {
        it = prune(registry.committedPoints, it);
      }
    }

    void finishRelease(DeferredRelease* release) {
      wlr_drm_syncobj_timeline_signal(release->timeline, release->point);
      wlr_drm_syncobj_timeline_unref(release->timeline);
      std::erase(release->registry->deferred, release);
      delete release;
    }

    void onLowerPointSignalled(wlr_drm_syncobj_timeline_waiter* waiter);

    // Signalling a point also completes every lower one, so the highest pending lower point is waited out first.
    void tryRelease(DeferredRelease* release) {
      SyncobjBufferlessRegistry& registry = *release->registry;
      std::optional<uint64_t> lower;
      if (release->acquirePoint && !pointSignalled(release->timeline, *release->acquirePoint)) {
        lower = release->acquirePoint;
      }
      pruneTimeline(registry, release->timeline);
      const auto it = registry.committedPoints.find(release->timeline);
      if (it != registry.committedPoints.end()) {
        for (uint64_t point : it->second) {
          if (point < release->point && (!lower || point > *lower)) {
            lower = point;
          }
        }
      }
      if (!lower
          || !wlr_drm_syncobj_timeline_waiter_init(
              &release->waiter, release->timeline, *lower, 0, release->loop, onLowerPointSignalled
          )) {
        finishRelease(release);
      }
    }

    void onLowerPointSignalled(wlr_drm_syncobj_timeline_waiter* waiter) {
      DeferredRelease* release;
      release = wl_container_of(waiter, release, waiter);
      wlr_drm_syncobj_timeline_waiter_finish(&release->waiter);
      tryRelease(release);
    }

    void recordCommittedPoint(SurfaceWatch& watch) {
      wlr_surface* surface = watch.surface;
      uint64_t point = 0;
      wlr_drm_syncobj_timeline* timeline =
          umbrielfx_linux_drm_syncobj_state_release_point(surface, &surface->pending, &point);
      if (timeline == nullptr) {
        return;
      }
      SyncobjBufferlessRegistry& registry = *watch.registry;
      pruneTimeline(registry, timeline);
      auto it = registry.committedPoints.find(timeline);
      if (it == registry.committedPoints.end()) {
        it = registry.committedPoints.emplace(wlr_drm_syncobj_timeline_ref(timeline), std::vector<uint64_t>{}).first;
      }
      it->second.push_back(point);
    }

    void onClientCommit(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, clientCommit);
      wlr_surface* surface = watch->surface;
      if ((surface->pending.committed & WLR_SURFACE_STATE_BUFFER) != 0 && surface->pending.buffer != nullptr) {
        recordCommittedPoint(*watch);
        return;
      }
      wlr_drm_syncobj_timeline* acquireTimeline = nullptr;
      uint64_t acquirePoint = 0;
      wlr_drm_syncobj_timeline* timeline = nullptr;
      uint64_t point = 0;
      if (!umbrielfx_linux_drm_syncobj_take_pending_points(
              surface, &acquireTimeline, &acquirePoint, &timeline, &point
          )) {
        return;
      }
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
      std::optional<uint64_t> sharedAcquire;
      if (timeline != nullptr && acquireTimeline == timeline && acquirePoint < point) {
        sharedAcquire = acquirePoint;
      }
      wlr_drm_syncobj_timeline_unref(acquireTimeline);
      if (timeline == nullptr) {
        return;
      }
      auto* release = new DeferredRelease();
      release->registry = watch->registry;
      release->loop = watch->loop;
      release->timeline = timeline;
      release->point = point;
      release->acquirePoint = sharedAcquire;
      watch->registry->deferred.push_back(release);
      tryRelease(release);
    }

    void onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      pruneAll(*watch->registry);
      wl_list_remove(&watch->clientCommit.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

  } // namespace

  SyncobjBufferlessCommit::SyncobjBufferlessCommit(wlr_compositor* compositor)
      : m_registry(std::make_unique<SyncobjBufferlessRegistry>()) {
    m_newSurface.notify = onNewSurface;
    wl_signal_add(&compositor->events.new_surface, &m_newSurface);
  }

  SyncobjBufferlessCommit::~SyncobjBufferlessCommit() {
    wl_list_remove(&m_newSurface.link);
    for (DeferredRelease* release : m_registry->deferred) {
      wlr_drm_syncobj_timeline_waiter_finish(&release->waiter);
      wlr_drm_syncobj_timeline_signal(release->timeline, release->point);
      wlr_drm_syncobj_timeline_unref(release->timeline);
      delete release;
    }
    for (const auto& [timeline, points] : m_registry->committedPoints) {
      wlr_drm_syncobj_timeline_unref(timeline);
    }
  }

  void SyncobjBufferlessCommit::onNewSurface(wl_listener* listener, void* data) {
    SyncobjBufferlessCommit* self;
    self = wl_container_of(listener, self, m_newSurface);
    // Added before linux-drm-syncobj adds its own client_commit listener, so this one runs first.
    auto* watch = new SurfaceWatch();
    watch->surface = static_cast<wlr_surface*>(data);
    watch->registry = self->m_registry.get();
    watch->loop = wl_display_get_event_loop(wl_client_get_display(wl_resource_get_client(watch->surface->resource)));
    watch->clientCommit.notify = onClientCommit;
    wl_signal_add(&watch->surface->events.client_commit, &watch->clientCommit);
    watch->destroy.notify = onSurfaceDestroy;
    wl_signal_add(&watch->surface->events.destroy, &watch->destroy);
  }

} // namespace umbriel
