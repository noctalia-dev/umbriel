#include "server/dmabuf_implicit_barrier.h"

#include "output/scanout_surface.h"
#include "server/syncobj_superseded_release.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <linux/dma-buf.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

namespace umbriel {

  namespace {

    struct SurfaceWatch;
    struct FenceLock;

    // A distinct plane fd whose write fence is pending. wl_event_loop_add_fd keeps its own duplicate of the fd.
    struct PlaneWait {
      FenceLock* lock = nullptr;
      wl_event_source* source = nullptr;
    };

    struct FenceLock {
      SurfaceWatch* watch = nullptr;
      uint32_t seq = 0;
      std::vector<PlaneWait*> planes;
    };

    struct WriteFences {
      std::array<int, WLR_DMABUF_MAX_PLANES> fds{};
      size_t count = 0;

      WriteFences() = default;
      WriteFences(const WriteFences&) = delete;
      WriteFences& operator=(const WriteFences&) = delete;
      ~WriteFences() { clear(); }

      void clear() {
        while (count != 0) {
          close(fds[--count]);
        }
      }
    };

    struct SurfaceWatch {
      wlr_surface* surface = nullptr;
      wl_event_loop* loop = nullptr;
      std::vector<FenceLock*> locks;
      WriteFences previous;
      wl_listener clientCommit{};
      wl_listener destroy{};
    };

    // POLLIN on a dmabuf waits for its write fences only. An fd that cannot be polled counts as ready.
    bool fenceSignalled(int fd) {
      pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
      int rc;
      do {
        rc = poll(&pfd, 1, 0);
      } while (rc < 0 && errno == EINTR);
      return rc != 0;
    }

    bool distinctPlane(const wlr_dmabuf_attributes& dmabuf, int i) {
      const int fd = dmabuf.fd[i];
      return fd >= 0 && std::find(dmabuf.fd, dmabuf.fd + i, fd) == dmabuf.fd + i;
    }

    // A DMA-BUF's reservation changes on reuse. Keep only a snapshot of the current writers, not
    // the buffer. A partial snapshot isn't sufficient: fall back to waiting on the whole commit.
    bool snapshotWrites(WriteFences& writes, const wlr_dmabuf_attributes& dmabuf) {
      for (int i = 0; i < dmabuf.n_planes; ++i) {
        if (!distinctPlane(dmabuf, i)) {
          continue;
        }
        dma_buf_export_sync_file snapshot{.flags = DMA_BUF_SYNC_READ, .fd = -1};
        int rc;
        do {
          rc = ioctl(dmabuf.fd[i], DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &snapshot);
        } while (rc < 0 && (errno == EINTR || errno == EAGAIN));
        if (rc < 0 || snapshot.fd < 0) {
          return false;
        }
        if (fenceSignalled(snapshot.fd)) {
          close(snapshot.fd);
        } else {
          writes.fds[writes.count++] = snapshot.fd;
        }
      }
      return true;
    }

    int onPlaneReadable(int /*fd*/, uint32_t /*mask*/, void* data) {
      auto* plane = static_cast<PlaneWait*>(data);
      FenceLock* lock = plane->lock;
      // A signalled dmabuf stays readable, so the level-triggered source must go before the loop reports it again.
      wl_event_source_remove(plane->source);
      std::erase(lock->planes, plane);
      delete plane;
      if (!lock->planes.empty()) {
        return 0;
      }
      SurfaceWatch* watch = lock->watch;
      std::erase(watch->locks, lock);
      const uint32_t seq = lock->seq;
      delete lock;
      SyncobjSupersededRelease::scheduleAfterUnlock(watch->surface);
      // May apply the cached state, and with it every later one no other lock holds back.
      wlr_surface_unlock_cached(watch->surface, seq);
      return 0;
    }

    void onClientCommit(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, clientCommit);
      wlr_surface* surface = watch->surface;
      if ((surface->pending.committed & WLR_SURFACE_STATE_BUFFER) == 0) {
        return;
      }
      uint64_t point = 0;
      wlr_dmabuf_attributes dmabuf{};
      if (surface->pending.buffer == nullptr
          || umbrielfx_linux_drm_syncobj_state_acquire_point(surface, &surface->pending, &point) != nullptr
          || !wlr_buffer_get_dmabuf(surface->pending.buffer, &dmabuf)) {
        watch->previous.clear();
        return;
      }

      FenceLock* lock = nullptr;
      const auto waitForPlane = [&](int fd) {
        if (fenceSignalled(fd)) {
          return;
        }
        if (lock == nullptr) {
          lock = new FenceLock();
          lock->watch = watch;
        }
        auto* plane = new PlaneWait();
        plane->lock = lock;
        plane->source = wl_event_loop_add_fd(watch->loop, fd, WL_EVENT_READABLE, onPlaneReadable, plane);
        if (plane->source == nullptr) {
          // Skip unpollable fds or resource-limit failures and keep any remaining plane waits.
          delete plane;
          return;
        }
        lock->planes.push_back(plane);
      };

      // SDL can request callbacks even with swap interval zero. Unlike explicit FIFO, a callback
      // here does not imply that the client is waiting on it to queue another frame.
      const bool pipeline =
          ScanoutSurface::active(surface) && !fx_renderer_ignores_implicit_fences(surface->compositor->renderer);
      WriteFences current;
      if (pipeline && snapshotWrites(current, dmabuf)) {
        // Only arm the predecessor after all exports succeeded. The loop duplicates registered
        // fds, so the local owner can close the predecessor's snapshots at function exit.
        auto& previous = watch->previous;
        for (size_t i = 0; i < previous.count; ++i) {
          waitForPlane(previous.fds[i]);
        }
        previous.fds.swap(current.fds);
        std::swap(previous.count, current.count);
      } else {
        // The current commit now waits for its own writers. wlroots cannot apply the next commit
        // ahead of it, even if direct scanout starts in the meantime.
        watch->previous.clear();
        for (int i = 0; i < dmabuf.n_planes; ++i) {
          if (distinctPlane(dmabuf, i)) {
            waitForPlane(dmabuf.fd[i]);
          }
        }
      }
      if (lock == nullptr) {
        return;
      }
      if (lock->planes.empty()) {
        delete lock;
        return;
      }
      lock->seq = wlr_surface_lock_pending(surface);
      watch->locks.push_back(lock);
    }

    void onSurfaceDestroy(wl_listener* listener, void* /*data*/) {
      SurfaceWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      for (FenceLock* lock : watch->locks) {
        for (PlaneWait* plane : lock->planes) {
          wl_event_source_remove(plane->source);
          delete plane;
        }
        wlr_surface_unlock_cached(watch->surface, lock->seq);
        delete lock;
      }
      wl_list_remove(&watch->clientCommit.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

  } // namespace

  DmabufImplicitBarrier::DmabufImplicitBarrier(wlr_compositor* compositor) {
    m_newSurface.notify = onNewSurface;
    wl_signal_add(&compositor->events.new_surface, &m_newSurface);
  }

  DmabufImplicitBarrier::~DmabufImplicitBarrier() { wl_list_remove(&m_newSurface.link); }

  void DmabufImplicitBarrier::onNewSurface(wl_listener* /*listener*/, void* data) {
    auto* watch = new SurfaceWatch();
    watch->surface = static_cast<wlr_surface*>(data);
    watch->loop = wl_display_get_event_loop(wl_client_get_display(wl_resource_get_client(watch->surface->resource)));
    watch->clientCommit.notify = onClientCommit;
    wl_signal_add(&watch->surface->events.client_commit, &watch->clientCommit);
    watch->destroy.notify = onSurfaceDestroy;
    wl_signal_add(&watch->surface->events.destroy, &watch->destroy);
  }

} // namespace umbriel
