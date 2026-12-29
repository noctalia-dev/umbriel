#pragma once

#include <memory>
#include <unordered_map>
#include <vector>
#include <wayland-server-core.h>

struct wlr_allocator;
struct wlr_backend;
struct wlr_renderer;

namespace umbriel {

  // Routing allocators for outputs of secondary GPUs, one per DRM backend.
  // An entry lives as long as its backend: wlroots destroys a backend's
  // outputs before it emits the backend's destroy signal, so no output, and no
  // renderer state of one, still refers to the allocator when it is freed.
  class DisplayGpuAllocators {
  public:
    DisplayGpuAllocators() = default;
    DisplayGpuAllocators(const DisplayGpuAllocators&) = delete;
    DisplayGpuAllocators& operator=(const DisplayGpuAllocators&) = delete;
    ~DisplayGpuAllocators();

    // Null only when the routing allocator itself cannot be created.
    wlr_allocator* get(wlr_backend* outputBackend, wlr_allocator* primary, wlr_renderer* renderer);
    // Detaches every allocator from its backend and hands it to the caller to destroy.
    std::vector<wlr_allocator*> release();
    void destroyAll();

  private:
    struct Entry {
      DisplayGpuAllocators* owner = nullptr;
      wlr_backend* backend = nullptr;
      wlr_allocator* allocator = nullptr;
      wl_listener backendDestroy{};
    };

    static void onBackendDestroy(wl_listener* listener, void* data);

    std::unordered_map<wlr_backend*, std::unique_ptr<Entry>> m_entries;
  };

} // namespace umbriel
