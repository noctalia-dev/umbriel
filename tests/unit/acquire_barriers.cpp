#include "check.h"
#include "output/scanout_surface.h"
#include "server/dmabuf_implicit_barrier.h"
#include "server/syncobj_acquire_barrier.h"
#include "server/syncobj_superseded_release.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <linux/dma-buf.h>
#include <stdexcept>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>
#include <xf86drm.h>

namespace {

  int planes[2]{-1, -1};
  int unwatchable = -1;
  int registrationError = EPERM;
  int failExport = -1;
  int transientErrors = 0;
  bool invalidSnapshot = false;
  int exported = -1;
  // Each submission has its own timeline so later frames can finish first.
  struct Producer {
    wlr_drm_syncobj_timeline timeline{};
    bool signalled = false;
  };
  std::array<Producer, 5> producers{};
  wlr_drm_syncobj_timeline release{};
  bool explicitSync = false;
  uint64_t released = 0;
  uint64_t releaseBase = 0;
  uint64_t waitingOn = 0;
  int redundantWaits = 0;
  struct Wait {
    wlr_drm_syncobj_timeline_waiter* waiter;
    uint64_t point;
    wlr_drm_syncobj_timeline_ready_callback ready;
  };
  std::vector<Wait> activeWaiters;

  void resetGlobals() {
    planes[0] = -1;
    planes[1] = -1;
    unwatchable = -1;
    registrationError = EPERM;
    failExport = -1;
    transientErrors = 0;
    invalidSnapshot = false;
    exported = -1;
    explicitSync = false;
    for (auto& producer : producers) {
      producer.signalled = false;
    }
    released = 0;
    releaseBase = 0;
    waitingOn = 0;
    redundantWaits = 0;
    activeWaiters.clear();
  }

  // Exercise the real surface locks and Wayland event loop without requiring a GPU or /dev/sw_sync.
  // The first cached state has a parent lock throughout, like a synchronized subsurface.
  struct Fixture {
    wl_display* display = wl_display_create();
    wl_event_loop* loop = wl_display_get_event_loop(display);
    int sockets[2]{};
    wl_client* client = nullptr;
    wlr_compositor compositor{};
    wlr_surface surface{};
    wlr_output output{};
    wlr_surface_output membership{};
    wlr_surface_state cached[5]{};
    wlr_buffer buffers[5]{};

    Fixture() {
      resetGlobals();
      if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        throw std::runtime_error("socketpair failed");
      }
      client = wl_client_create(display, sockets[0]);
      surface.resource = wl_resource_create(client, &wl_surface_interface, 1, 0);
      surface.compositor = &compositor;
      wl_signal_init(&compositor.events.new_surface);
      wl_signal_init(&surface.events.client_commit);
      wl_signal_init(&surface.events.commit);
      wl_signal_init(&surface.events.unmap);
      wl_signal_init(&surface.events.destroy);
      wl_signal_init(&output.events.commit);
      wl_signal_init(&output.events.destroy);
      output.enabled = true;
      membership.output = &output;
      membership.surface = &surface;
      wl_list_init(&surface.current_outputs);
      wl_list_insert(&surface.current_outputs, &membership.link);
      wl_list_init(&surface.cached);
      wl_list_init(&surface.pending.frame_callback_list);
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    void commit(unsigned index, bool withBuffer = true, bool requestFrame = false) {
      auto& pending = surface.pending;
      pending.seq = index + 1;
      pending.buffer = withBuffer ? &buffers[index] : nullptr;
      pending.committed = WLR_SURFACE_STATE_BUFFER;
      pending.cached_state_locks = index == 0 ? 1 : 0;
      wl_list callback{};
      if (requestFrame) {
        wl_list_insert(&pending.frame_callback_list, &callback);
      }
      wl_signal_emit_mutable(&surface.events.client_commit, &surface);
      if (requestFrame) {
        wl_list_remove(&callback);
      }
      cached[index] = pending;
      wl_list_insert(surface.cached.prev, &cached[index].cached_state_link);
      ++pending.seq;
    }

    void complete(uint64_t point) {
      producers.at(point - 1).signalled = true;
      // Signalling a point wakes every waiter on it, including accidental duplicates.
      for (size_t i = activeWaiters.size(); i > 0; --i) {
        const Wait wait = activeWaiters[i - 1];
        if (wait.point == point) {
          wait.ready(wait.waiter); // Removes this entry.
        }
      }
      wl_event_loop_dispatch_idle(loop);
    }

    ~Fixture() {
      if (!wl_list_empty(&surface.events.destroy.listener_list)) {
        wl_signal_emit_mutable(&surface.events.destroy, &surface);
      }
      CHECK(activeWaiters.empty());
      wl_client_destroy(client);
      close(sockets[1]);
      wl_display_destroy(display);
      resetGlobals();
    }
  };

} // namespace

extern "C" {

wl_event_source* __real_wl_event_loop_add_fd(wl_event_loop*, int, uint32_t, wl_event_loop_fd_func_t, void*);

wl_event_source*
__wrap_wl_event_loop_add_fd(wl_event_loop* loop, int fd, uint32_t mask, wl_event_loop_fd_func_t callback, void* data) {
  if (fd == unwatchable) {
    errno = registrationError;
    return nullptr;
  }
  return __real_wl_event_loop_add_fd(loop, fd, mask, callback, data);
}

bool __wrap_wlr_buffer_get_dmabuf(wlr_buffer*, wlr_dmabuf_attributes* attrs) {
  attrs->n_planes = 2;
  attrs->fd[0] = planes[0];
  attrs->fd[1] = planes[1];
  return true;
}

bool __wrap_fx_renderer_ignores_implicit_fences(wlr_renderer*) { return false; }

#ifdef __GLIBC__
int __wrap_ioctl(int fd, unsigned long request, ...) {
#else
int __wrap_ioctl(int fd, int request, ...) {
#endif
  CHECK_EQ(static_cast<uint32_t>(request), static_cast<uint32_t>(DMA_BUF_IOCTL_EXPORT_SYNC_FILE));
  if (transientErrors > 0) {
    errno = --transientErrors ? EINTR : EAGAIN;
    return -1;
  }
  if (fd == failExport) {
    if (invalidSnapshot) {
      return 0; // The descriptor was left at -1.
    }
    errno = EOPNOTSUPP;
    return -1;
  }
  va_list args;
  va_start(args, request);
  auto* snapshot = va_arg(args, dma_buf_export_sync_file*);
  va_end(args);
  snapshot->fd = exported = dup(fd);
  return snapshot->fd < 0 ? -1 : 0;
}

wlr_drm_syncobj_timeline*
__wrap_umbrielfx_linux_drm_syncobj_state_acquire_point(wlr_surface*, wlr_surface_state* state, uint64_t* point) {
  *point = state->seq;
  return explicitSync ? &producers.at(*point - 1).timeline : nullptr;
}

wlr_drm_syncobj_timeline*
__wrap_umbrielfx_linux_drm_syncobj_state_release_point(wlr_surface*, wlr_surface_state* state, uint64_t* point) {
  *point = releaseBase + state->seq;
  return &release;
}

bool wlr_drm_syncobj_timeline_check(wlr_drm_syncobj_timeline* timeline, uint64_t point, uint32_t flags, bool* result) {
  *result = timeline == &release ? point <= released
                                 : (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE) || producers.at(point - 1).signalled;
  return true;
}

bool wlr_drm_syncobj_timeline_signal(wlr_drm_syncobj_timeline* timeline, uint64_t point) {
  CHECK_EQ(timeline, &release);
  released = point;
  return true;
}

bool wlr_drm_syncobj_timeline_waiter_init(
    wlr_drm_syncobj_timeline_waiter* waiter, wlr_drm_syncobj_timeline* timeline, uint64_t point, uint32_t flags,
    wl_event_loop*, wlr_drm_syncobj_timeline_ready_callback callback
) {
  if (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE) {
    ++redundantWaits;
    return false;
  }
  waitingOn = point;
  CHECK_EQ(timeline, &producers.at(point - 1).timeline);
  activeWaiters.push_back({waiter, point, callback});
  return true;
}

void wlr_drm_syncobj_timeline_waiter_finish(wlr_drm_syncobj_timeline_waiter* waiter) {
  CHECK_EQ(std::erase_if(activeWaiters, [waiter](const Wait& wait) { return wait.waiter == waiter; }), 1U);
}

} // extern "C"

namespace {

  void checkRegistrationFailure(int error) {
    Fixture f;
    registrationError = error;
    umbriel::DmabufImplicitBarrier barrier(&f.compositor);
    wl_signal_emit_mutable(&f.compositor.events.new_surface, &f.surface);
    planes[0] = eventfd(0, EFD_CLOEXEC);
    planes[1] = unwatchable = eventfd(0, EFD_CLOEXEC);
    f.commit(0);
    CHECK_EQ(f.cached[0].cached_state_locks, 2U);
    CHECK_EQ(eventfd_write(planes[0], 1), 0);
    wl_event_loop_dispatch(f.loop, 0);
    CHECK_EQ(f.cached[0].cached_state_locks, 1U);
    wl_client_flush(f.client);
    char byte;
    CHECK_EQ(recv(f.sockets[1], &byte, 1, MSG_DONTWAIT), -1);
    CHECK_EQ(errno, EAGAIN);
    close(planes[0]);
    close(planes[1]);
  }

  void checkSnapshotFailure(bool invalidFd) {
    Fixture f;
    invalidSnapshot = invalidFd;
    transientErrors = 2;
    umbriel::ScanoutSurface owner(&f.output);
    owner.set(&f.surface);
    umbriel::DmabufImplicitBarrier barrier(&f.compositor);
    wl_signal_emit_mutable(&f.compositor.events.new_surface, &f.surface);
    planes[0] = planes[1] = eventfd(0, EFD_CLOEXEC);
    f.commit(0);
    CHECK_EQ(transientErrors, 0);
    CHECK_EQ(f.cached[0].cached_state_locks, 1U);
    close(planes[0]); // The unsignalled predecessor snapshot is now the only reference.
    planes[0] = eventfd(0, EFD_CLOEXEC);
    planes[1] = failExport = eventfd(0, EFD_CLOEXEC);
    f.commit(1);
    CHECK_EQ(f.cached[1].cached_state_locks, 1U);
    CHECK_EQ(eventfd_write(planes[0], 1), 0);
    wl_event_loop_dispatch(f.loop, 0);
    CHECK_EQ(f.cached[1].cached_state_locks, 1U);
    CHECK_EQ(eventfd_write(planes[1], 1), 0);
    wl_event_loop_dispatch(f.loop, 0);
    CHECK_EQ(f.cached[1].cached_state_locks, 0U);
    CHECK(exported >= 0);
    CHECK_EQ(eventfd_write(exported, 1), -1);
    CHECK_EQ(errno, EBADF);
    close(planes[0]);
    close(planes[1]);
  }

  struct ScanoutFixture : Fixture {
    umbriel::ScanoutSurface owner{&output};
    umbriel::SyncobjAcquireBarrier barrier{&compositor};

    void watch() {
      explicitSync = true;
      owner.set(&surface);
      wl_signal_emit_mutable(&compositor.events.new_surface, &surface);
    }
  };

} // namespace

UMBRIEL_TEST(materializedReplacementReleasesItsPredecessorOnlyAfterBarrierUnlock) {
  ScanoutFixture f;
  umbriel::SyncobjSupersededRelease releases(&f.compositor);
  f.watch();
  f.commit(0);
  f.commit(1);
  wl_event_loop_dispatch_idle(f.loop);
  CHECK_EQ(released, 0U);
  CHECK_EQ(redundantWaits, 0);
  CHECK_EQ(waitingOn, 1U);
  CHECK_EQ(f.cached[1].cached_state_locks, 1U);
  CHECK_EQ(activeWaiters.size(), 1U);
  f.complete(1);
  CHECK_EQ(f.cached[1].cached_state_locks, 0U);
  CHECK_EQ(released, 1U);
}

UMBRIEL_TEST(appliedSubsurfaceSequencesCanReleaseAgainAfterWrap) {
  Fixture f;
  umbriel::SyncobjSupersededRelease releases(&f.compositor);
  wl_signal_emit_mutable(&f.compositor.events.new_surface, &f.surface);
  f.commit(0);
  f.commit(1);
  wl_event_loop_dispatch_idle(f.loop);
  CHECK_EQ(released, 1U);

  // The parent applies both states. A later batch reuses the 32-bit sequences after wrap, but its release points
  // keep increasing. No idle inspection is needed between batches to forget the old releases.
  for (unsigned i : {0U, 1U}) {
    f.surface.current.seq = f.cached[i].seq;
    wl_signal_emit_mutable(&f.surface.events.commit, &f.surface);
    wl_list_remove(&f.cached[i].cached_state_link);
  }
  released = 2;
  releaseBase = 2;
  f.commit(0);
  f.commit(1);
  wl_event_loop_dispatch_idle(f.loop);
  CHECK_EQ(released, 3U);
}

UMBRIEL_TEST(periodicCallbackDoesNotCollapseTwoMailboxFrames) {
  ScanoutFixture f;
  f.watch();
  f.commit(0);
  f.commit(1);
  f.commit(2, true, true);
  f.commit(3);
  f.complete(1);
  f.complete(2);
  CHECK_EQ(f.cached[2].cached_state_locks, 0U);
  CHECK_EQ(f.cached[3].cached_state_locks, 1U);
  f.complete(3);
  CHECK_EQ(f.cached[3].cached_state_locks, 0U);
}

UMBRIEL_TEST(overlappingFrameCallbacksKeepIndependentWaits) {
  ScanoutFixture f;
  f.watch();
  f.commit(0, true, true);
  f.commit(1, true, true);
  f.complete(1);
  CHECK_EQ(f.cached[0].cached_state_locks, 1U); // Parent lock only.
  CHECK_EQ(f.cached[1].cached_state_locks, 1U);
  f.complete(2);
  CHECK_EQ(f.cached[1].cached_state_locks, 0U);
}

UMBRIEL_TEST(callbackAfterDrainDoesNotReleaseItsSuccessor) {
  ScanoutFixture f;
  f.watch();
  f.commit(0);
  f.commit(1);
  f.complete(1);
  f.commit(2, true, true);
  f.commit(3);
  f.complete(3);
  CHECK_EQ(f.cached[2].cached_state_locks, 0U);
  CHECK_EQ(f.cached[3].cached_state_locks, 1U);
  f.complete(4);
  CHECK_EQ(f.cached[3].cached_state_locks, 0U);
}

UMBRIEL_TEST(outOfOrderCompletionPreservesOlderPipelineWait) {
  ScanoutFixture f;
  f.watch();
  f.commit(0);
  f.commit(1);
  f.commit(2);
  f.complete(2);
  CHECK_EQ(f.cached[1].cached_state_locks, 1U);
  CHECK_EQ(f.cached[2].cached_state_locks, 0U);
  f.commit(3, true, true);
  CHECK_EQ(f.cached[3].cached_state_locks, 1U);
  f.complete(3);
  CHECK_EQ(f.cached[3].cached_state_locks, 0U);
  CHECK_EQ(f.cached[1].cached_state_locks, 1U);
}

UMBRIEL_TEST(destroyReleasesOnlyTheOutstandingAcquireLocks) {
  ScanoutFixture f;
  f.watch();
  f.commit(0, true, true);
  f.commit(1);
  CHECK_EQ(activeWaiters.size(), 2U);
  wl_signal_emit_mutable(&f.surface.events.destroy, &f.surface);
  CHECK(activeWaiters.empty());
  CHECK_EQ(f.cached[0].cached_state_locks, 1U); // The parent's lock survives.
  CHECK_EQ(f.cached[1].cached_state_locks, 0U);
}

UMBRIEL_TEST(scanoutReentryKeepsCompositedWaitUntilDrain) {
  ScanoutFixture f;
  f.watch();
  f.commit(0);
  f.commit(1);
  f.owner.set(nullptr);
  f.commit(2);
  f.owner.set(&f.surface);
  f.commit(3);
  f.complete(1);
  f.complete(3);
  CHECK_EQ(f.cached[2].cached_state_locks, 0U);
  CHECK_EQ(f.cached[3].cached_state_locks, 1U);
  f.complete(4);
  f.commit(4);
  CHECK_EQ(f.cached[4].cached_state_locks, 0U); // Previous point is already ready.
}

UMBRIEL_TEST(bufferlessCommitPreservesPredecessorButNullBufferClearsIt) {
  ScanoutFixture f;
  f.watch();
  f.commit(0);
  f.surface.pending.committed = 0;
  wl_signal_emit_mutable(&f.surface.events.client_commit, &f.surface);
  f.commit(1);
  CHECK_EQ(waitingOn, 1U);
  CHECK_EQ(f.cached[1].cached_state_locks, 1U);
  f.complete(1);
  f.commit(2, false);
  wl_signal_emit_mutable(&f.surface.events.unmap, &f.surface);
  CHECK(!umbriel::ScanoutSurface::active(&f.surface));
  f.owner.set(&f.surface);
  f.commit(3);
  CHECK_EQ(f.cached[3].cached_state_locks, 0U);
}

UMBRIEL_TEST(unwatchablePlaneDoesNotDisconnectClientOrStrandTheOtherPlane) {
  checkRegistrationFailure(EPERM);
  checkRegistrationFailure(EMFILE);
}

UMBRIEL_TEST(partialSnapshotFailureWaitsOnlyForCurrentWriters) {
  checkSnapshotFailure(false);
  checkSnapshotFailure(true);
}

int main() {
  // Keep the process-local timelines alive as individual surface references come and go.
  for (auto& producer : producers) {
    wlr_drm_syncobj_timeline_ref(&producer.timeline);
  }
  wlr_drm_syncobj_timeline_ref(&release);
  return RUN_TESTS();
}
