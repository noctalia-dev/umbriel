#include "server/syncobj_bufferless_commit.h"

#include "core/log.h"
#include "wlr.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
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
      wl_client* client = nullptr;
      wl_event_loop* loop = nullptr;
      wlr_drm_syncobj_timeline* timeline = nullptr;
      uint64_t point = 0;
      uint64_t serial = 0;
      wlr_drm_syncobj_timeline_waiter waiter{};
      bool waiting = false;
      bool warned = false;
    };

    struct CommittedPoint {
      uint64_t point = 0;
      uint64_t serial = 0;
    };

    struct PendingPoints {
      wl_client* client = nullptr;
      std::vector<CommittedPoint> points;
    };

    struct BufferAcquire {
      wl_client* client = nullptr;
      wlr_drm_syncobj_timeline* timeline = nullptr;
      uint64_t point = 0;
      uint64_t serial = 0;
    };

    struct ClientWatch {
      SyncobjBufferlessRegistry* registry = nullptr;
      wl_client* client = nullptr;
      wl_listener destroy{};
    };

    using PendingMap = std::unordered_map<wlr_drm_syncobj_timeline*, PendingPoints>;

  } // namespace

  // Shared by every surface, since clients can use one timeline for several surfaces.
  struct SyncobjBufferlessRegistry {
    // Acquire and release points the client committed that may still be pending.
    PendingMap pendingPoints;
    std::vector<BufferAcquire> bufferAcquires;
    uint64_t nextSerial = 0;
    std::vector<DeferredRelease*> deferred;
    std::unordered_map<wl_client*, ClientWatch*> clients;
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

    PendingMap::iterator prune(PendingMap& map, PendingMap::iterator it) {
      wlr_drm_syncobj_timeline* timeline = it->first;
      std::erase_if(it->second.points, [timeline](const CommittedPoint& committed) {
        return pointSignalled(timeline, committed.point);
      });
      if (!it->second.points.empty()) {
        return std::next(it);
      }
      wlr_drm_syncobj_timeline_unref(timeline);
      return map.erase(it);
    }

    void pruneAcquires(SyncobjBufferlessRegistry& registry) {
      std::erase_if(registry.bufferAcquires, [](const BufferAcquire& acquire) {
        if (!pointSignalled(acquire.timeline, acquire.point)) {
          return false;
        }
        wlr_drm_syncobj_timeline_unref(acquire.timeline);
        return true;
      });
    }

    void pruneAll(SyncobjBufferlessRegistry& registry) {
      for (auto it = registry.pendingPoints.begin(); it != registry.pendingPoints.end();) {
        it = prune(registry.pendingPoints, it);
      }
      pruneAcquires(registry);
    }

    // The lowest point the client committed on the timeline before the given serial that is still pending, if any.
    std::optional<uint64_t>
    lowestPending(SyncobjBufferlessRegistry& registry, wlr_drm_syncobj_timeline* timeline, uint64_t before) {
      auto it = registry.pendingPoints.find(timeline);
      if (it == registry.pendingPoints.end()) {
        return std::nullopt;
      }
      prune(registry.pendingPoints, it);
      it = registry.pendingPoints.find(timeline);
      if (it == registry.pendingPoints.end()) {
        return std::nullopt;
      }
      std::optional<uint64_t> lowest;
      for (const CommittedPoint& committed : it->second.points) {
        if (committed.serial < before && (!lowest || committed.point < *lowest)) {
          lowest = committed.point;
        }
      }
      return lowest;
    }

    // A pending acquire point of a buffer the client committed before the release, if any.
    const BufferAcquire* earlierAcquire(SyncobjBufferlessRegistry& registry, const DeferredRelease& release) {
      pruneAcquires(registry);
      const auto it = std::ranges::find_if(registry.bufferAcquires, [&release](const BufferAcquire& acquire) {
        return acquire.client == release.client && acquire.serial < release.serial;
      });
      return it == registry.bufferAcquires.end() ? nullptr : &*it;
    }

    void disarm(DeferredRelease& release) {
      if (release.waiting) {
        wlr_drm_syncobj_timeline_waiter_finish(&release.waiter);
        release.waiting = false;
      }
    }

    void dropRelease(DeferredRelease* release) {
      disarm(*release);
      wlr_drm_syncobj_timeline_unref(release->timeline);
      delete release;
    }

    void finishRelease(DeferredRelease* release) {
      if (!pointSignalled(release->timeline, release->point)) {
        wlr_drm_syncobj_timeline_signal(release->timeline, release->point);
      }
      std::erase(release->registry->deferred, release);
      dropRelease(release);
    }

    void tryRelease(DeferredRelease* release);

    void onBlockingPointSignalled(wlr_drm_syncobj_timeline_waiter* waiter) {
      DeferredRelease* release;
      release = wl_container_of(waiter, release, waiter);
      disarm(*release);
      tryRelease(release);
    }

    // Signalling a point also completes every lower one, so the release waits until none of the points the client
    // committed before it at or below it on its timeline is pending. Another import of the same syncobj cannot be
    // matched, so it also waits for the acquire points of the buffers the client committed before it. Later commits
    // never hold it, since they may depend on it.
    void tryRelease(DeferredRelease* release) {
      wlr_drm_syncobj_timeline* timeline = release->timeline;
      uint64_t point = 0;
      if (const BufferAcquire* acquire = earlierAcquire(*release->registry, *release)) {
        timeline = acquire->timeline;
        point = acquire->point;
      } else if (
          const std::optional<uint64_t> lower = lowestPending(*release->registry, release->timeline, release->serial);
          lower && *lower <= release->point
      ) {
        point = *lower;
      } else {
        finishRelease(release);
        return;
      }
      release->waiting = wlr_drm_syncobj_timeline_waiter_init(
          &release->waiter, timeline, point, 0, release->loop, onBlockingPointSignalled
      );
      // Retried on the client's next commit; signalling now could complete a point still in use.
      if (!release->waiting && !release->warned) {
        release->warned = true;
        kLog.warn("cannot wait for a pending explicit-sync point; holding a dropped release point");
      }
    }

    void onClientDestroy(wl_listener* listener, void* /*data*/) {
      ClientWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      SyncobjBufferlessRegistry& registry = *watch->registry;
      wl_client* client = watch->client;
      std::erase_if(registry.deferred, [client](DeferredRelease* release) {
        if (release->client != client) {
          return false;
        }
        dropRelease(release);
        return true;
      });
      std::erase_if(registry.pendingPoints, [client](const auto& entry) {
        if (entry.second.client != client) {
          return false;
        }
        wlr_drm_syncobj_timeline_unref(entry.first);
        return true;
      });
      std::erase_if(registry.bufferAcquires, [client](const BufferAcquire& acquire) {
        if (acquire.client != client) {
          return false;
        }
        wlr_drm_syncobj_timeline_unref(acquire.timeline);
        return true;
      });
      registry.clients.erase(client);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

    // A client that is gone no longer uses its buffers, and its pending points may never signal.
    void watchClient(SyncobjBufferlessRegistry& registry, wl_client* client) {
      if (registry.clients.contains(client)) {
        return;
      }
      auto* watch = new ClientWatch();
      watch->registry = &registry;
      watch->client = client;
      watch->destroy.notify = onClientDestroy;
      wl_client_add_destroy_listener(client, &watch->destroy);
      registry.clients.emplace(client, watch);
    }

    void recordPoint(
        SyncobjBufferlessRegistry& registry, wl_client* client, wlr_drm_syncobj_timeline* timeline, uint64_t point
    ) {
      watchClient(registry, client);
      auto it = registry.pendingPoints.find(timeline);
      if (it != registry.pendingPoints.end()) {
        prune(registry.pendingPoints, it);
        it = registry.pendingPoints.find(timeline);
      }
      if (it == registry.pendingPoints.end()) {
        it = registry.pendingPoints.emplace(wlr_drm_syncobj_timeline_ref(timeline), PendingPoints{client, {}}).first;
      }
      it->second.points.push_back({point, registry.nextSerial++});
    }

    void recordBufferPoints(SurfaceWatch& watch, wl_client* client) {
      wlr_surface* surface = watch.surface;
      uint64_t point = 0;
      if (wlr_drm_syncobj_timeline* acquire =
              umbrielfx_linux_drm_syncobj_state_acquire_point(surface, &surface->pending, &point)) {
        SyncobjBufferlessRegistry& registry = *watch.registry;
        recordPoint(registry, client, acquire, point);
        pruneAcquires(registry);
        registry.bufferAcquires.push_back(
            {client, wlr_drm_syncobj_timeline_ref(acquire), point, registry.nextSerial++}
        );
      }
      if (wlr_drm_syncobj_timeline* release =
              umbrielfx_linux_drm_syncobj_state_release_point(surface, &surface->pending, &point)) {
        recordPoint(*watch.registry, client, release, point);
      }
    }

    void retryHeldReleases(SyncobjBufferlessRegistry& registry, const wl_client* client) {
      std::vector<DeferredRelease*> held;
      std::ranges::copy_if(registry.deferred, std::back_inserter(held), [client](const DeferredRelease* release) {
        return release->client == client && !release->waiting;
      });
      for (DeferredRelease* release : held) {
        tryRelease(release);
      }
    }

    void dropBufferlessPoints(SurfaceWatch& watch, wl_client* client) {
      wlr_surface* surface = watch.surface;
      wlr_drm_syncobj_timeline* acquireTimeline = nullptr;
      uint64_t acquirePoint = 0;
      wlr_drm_syncobj_timeline* timeline = nullptr;
      uint64_t point = 0;
      if (!umbrielfx_linux_drm_syncobj_take_pending_points(
              surface, &acquireTimeline, &acquirePoint, &timeline, &point
          )) {
        return;
      }
      if (!watch.logged) {
        watch.logged = true;
        pid_t pid = 0;
        wl_client_get_credentials(client, &pid, nullptr, nullptr);
        kLog.info(
            "ignored explicit-sync points on a commit without a buffer (pid {}); further ones on this surface are "
            "ignored silently",
            pid
        );
      }
      if (acquireTimeline != nullptr) {
        recordPoint(*watch.registry, client, acquireTimeline, acquirePoint);
        wlr_drm_syncobj_timeline_unref(acquireTimeline);
      }
      if (timeline == nullptr) {
        return;
      }
      auto* release = new DeferredRelease();
      release->registry = watch.registry;
      release->client = client;
      release->loop = watch.loop;
      release->timeline = timeline;
      release->point = point;
      release->serial = watch.registry->nextSerial;
      watch.registry->deferred.push_back(release);
      tryRelease(release);
    }

    void onClientCommit(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, clientCommit);
      wlr_surface* surface = watch->surface;
      wl_client* client = wl_resource_get_client(surface->resource);
      retryHeldReleases(*watch->registry, client);
      if ((surface->pending.committed & WLR_SURFACE_STATE_BUFFER) != 0 && surface->pending.buffer != nullptr) {
        recordBufferPoints(*watch, client);
      } else {
        dropBufferlessPoints(*watch, client);
      }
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
      wlr_drm_syncobj_timeline_signal(release->timeline, release->point);
      dropRelease(release);
    }
    for (const auto& [timeline, pending] : m_registry->pendingPoints) {
      wlr_drm_syncobj_timeline_unref(timeline);
    }
    for (const BufferAcquire& acquire : m_registry->bufferAcquires) {
      wlr_drm_syncobj_timeline_unref(acquire.timeline);
    }
    for (const auto& [client, watch] : m_registry->clients) {
      wl_list_remove(&watch->destroy.link);
      delete watch;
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
