#include "server/display_gpu_allocators.h"

#include "check.h"
#include "wlr.h"

extern "C" {
#include <wlr/backend/interface.h>
#include <wlr/render/allocator.h>
#include <wlr/render/interface.h>
}

using umbriel::DisplayGpuAllocators;

namespace {

  // No buffer caps and no DRM FD: the output GPU has no allocator, as when
  // wlroots cannot create one, so only the routing allocator is created.
  const wlr_backend_impl backendImpl{};

  wlr_render_pass* beginBufferPass(wlr_renderer*, wlr_buffer*, const wlr_buffer_pass_options*) { return nullptr; }
  const wlr_drm_format_set* textureFormats(wlr_renderer*, uint32_t) { return nullptr; }
  wlr_renderer_impl makeRendererImpl() {
    wlr_renderer_impl impl{};
    impl.get_texture_formats = textureFormats;
    impl.begin_buffer_pass = beginBufferPass;
    return impl;
  }
  const wlr_renderer_impl rendererImpl = makeRendererImpl();

  struct DestroyCounter {
    wl_listener listener{};
    int count = 0;

    void watch(wlr_allocator* allocator) {
      listener.notify = [](wl_listener* l, void*) {
        DestroyCounter* self = nullptr;
        self = wl_container_of(l, self, listener);
        ++self->count;
        wl_list_remove(&self->listener.link);
      };
      wl_signal_add(&allocator->events.destroy, &listener);
    }
  };

  struct Fixture {
    wlr_backend backend{};
    wlr_renderer renderer{};

    Fixture() {
      wlr_backend_init(&backend, &backendImpl);
      wlr_renderer_init(&renderer, &rendererImpl, WLR_BUFFER_CAP_DMABUF);
    }
  };

} // namespace

UMBRIEL_TEST(oneAllocatorPerBackend) {
  Fixture f;
  DisplayGpuAllocators allocators;
  wlr_allocator* first = allocators.get(&f.backend, nullptr, &f.renderer);
  CHECK(first != nullptr);
  CHECK(allocators.get(&f.backend, nullptr, &f.renderer) == first);
  wlr_backend_finish(&f.backend);
}

UMBRIEL_TEST(backendDestroyFreesItsAllocator) {
  Fixture f;
  DisplayGpuAllocators allocators;
  DestroyCounter old;
  old.watch(allocators.get(&f.backend, nullptr, &f.renderer));
  wlr_backend_finish(&f.backend);
  CHECK_EQ(old.count, 1);

  // A backend created at the same address gets a new allocator, not the freed one.
  wlr_backend_init(&f.backend, &backendImpl);
  DestroyCounter fresh;
  fresh.watch(allocators.get(&f.backend, nullptr, &f.renderer));
  CHECK_EQ(fresh.count, 0);
  wlr_backend_finish(&f.backend);
  CHECK_EQ(fresh.count, 1);
}

UMBRIEL_TEST(releasedAllocatorsOutliveTheirBackend) {
  Fixture f;
  DisplayGpuAllocators allocators;
  wlr_allocator* allocator = allocators.get(&f.backend, nullptr, &f.renderer);
  DestroyCounter counter;
  counter.watch(allocator);
  const auto released = allocators.release();
  CHECK_EQ(released.size(), 1U);
  wlr_backend_finish(&f.backend);
  CHECK_EQ(counter.count, 0);
  wlr_allocator_destroy(released.front());
  CHECK_EQ(counter.count, 1);
}

UMBRIEL_TEST(destroyAllDetachesFromBackends) {
  Fixture f;
  DestroyCounter counter;
  {
    DisplayGpuAllocators allocators;
    counter.watch(allocators.get(&f.backend, nullptr, &f.renderer));
  }
  CHECK_EQ(counter.count, 1);
  // No listener is left on the backend.
  wlr_backend_finish(&f.backend);
  CHECK_EQ(counter.count, 1);
}

int main() { return RUN_TESTS(); }
