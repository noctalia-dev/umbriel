#include "server/syncobj_acquire_barrier.h"

#include "check.h"
#include "wlr.h"

#include <cstring>
#include <memory>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>
#include <xf86drm.h>

namespace {
  const char* driver = "i915";
  int renderFd = 7;
  bool versionAvailable = true;
  bool explicitPoint = true;
  int driverQueries = 0;
  int completionChecks = 0;
  wlr_drm_syncobj_timeline timeline{};
} // namespace

extern "C" int __wrap_wlr_renderer_get_drm_fd(wlr_renderer*) { return renderFd; }

extern "C" drmVersion* __wrap_drmGetVersion(int) {
  ++driverQueries;
  static drmVersion version{};
  version.name = const_cast<char*>(driver);
  version.name_len = static_cast<int>(std::strlen(driver));
  return versionAvailable ? &version : nullptr;
}

extern "C" void __wrap_drmFreeVersion(drmVersion*) {}

extern "C" wlr_drm_syncobj_timeline*
__wrap_umbrielfx_linux_drm_syncobj_state_acquire_point(wlr_surface*, wlr_surface_state*, uint64_t* point) {
  *point = 1;
  return explicitPoint ? &timeline : nullptr;
}

extern "C" bool
__wrap_wlr_drm_syncobj_timeline_check(wlr_drm_syncobj_timeline*, uint64_t, uint32_t flags, bool* signalled) {
  CHECK(flags == DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT);
  ++completionChecks;
  *signalled = true;
  return true;
}

namespace {
  struct Fixture {
    wl_display* display = nullptr;
    wl_client* client = nullptr;
    int peer = -1;
    wlr_compositor compositor{};
    wlr_surface surface{};
    wlr_renderer renderer{};
    wlr_renderer replacement{};
    wlr_buffer buffer{};
    std::unique_ptr<umbriel::SyncobjAcquireBarrier> barrier;

    Fixture() {
      driver = "i915";
      renderFd = 7;
      versionAvailable = explicitPoint = true;
      driverQueries = completionChecks = 0;
      display = wl_display_create();
      CHECK(display != nullptr);
      int pair[2];
      CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
      client = wl_client_create(display, pair[0]);
      CHECK(client != nullptr);
      peer = pair[1];
      wl_signal_init(&compositor.events.new_surface);
      compositor.renderer = &renderer;
      surface.compositor = &compositor;
      surface.resource = wl_resource_create(client, &wl_surface_interface, 6, 0);
      CHECK(surface.resource != nullptr);
      wl_signal_init(&surface.events.client_commit);
      wl_signal_init(&surface.events.destroy);
      surface.pending.committed = WLR_SURFACE_STATE_BUFFER;
      surface.pending.buffer = &buffer;
      barrier = std::make_unique<umbriel::SyncobjAcquireBarrier>(&compositor);
      wl_signal_emit_mutable(&compositor.events.new_surface, &surface);
    }

    ~Fixture() {
      wl_signal_emit_mutable(&surface.events.destroy, nullptr);
      barrier.reset();
      wl_client_destroy(client);
      close(peer);
      wl_display_destroy(display);
    }

    void commit() { wl_signal_emit_mutable(&surface.events.client_commit, nullptr); }
  };
} // namespace

UMBRIEL_TEST(intelCommitsDoNotWaitForAcquireCompletion) {
  for (const char* name : {"i915", "xe"}) {
    Fixture f;
    driver = name;
    f.commit();
    f.commit();
    CHECK(driverQueries == 1);
    CHECK(completionChecks == 0);
  }
}

UMBRIEL_TEST(otherDriversRetainTheCompletionGate) {
  for (const char* name : {"nvidia-drm", "nouveau", "amdgpu", "unknown", ""}) {
    Fixture f;
    driver = name;
    f.commit();
    CHECK(driverQueries == 1);
    CHECK(completionChecks == 1);
  }
}

UMBRIEL_TEST(unidentifiedRenderersRetainTheCompletionGate) {
  {
    Fixture f;
    versionAvailable = false;
    f.commit();
    CHECK(completionChecks == 1);
  }
  {
    Fixture f;
    renderFd = -1;
    f.commit();
    CHECK(driverQueries == 0);
    CHECK(completionChecks == 1);
  }
}

UMBRIEL_TEST(rendererReplacementRefreshesThePolicy) {
  Fixture f;
  f.commit();
  CHECK(completionChecks == 0);
  driver = "nvidia-drm";
  f.compositor.renderer = &f.replacement;
  f.commit();
  CHECK(completionChecks == 1);
  driver = "i915";
  f.compositor.renderer = &f.renderer;
  f.commit();
  CHECK(completionChecks == 1);
  CHECK(driverQueries == 3);
}

UMBRIEL_TEST(implicitAndBufferlessCommitsDoNotQueryTheRenderer) {
  Fixture f;
  explicitPoint = false;
  f.commit();
  explicitPoint = true;
  f.surface.pending.buffer = nullptr;
  f.commit();
  f.surface.pending.buffer = &f.buffer;
  f.surface.pending.committed = 0;
  f.commit();
  CHECK(driverQueries == 0);
  CHECK(completionChecks == 0);
}

int main() { return RUN_TESTS(); }
