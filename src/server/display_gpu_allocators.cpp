#include "server/display_gpu_allocators.h"

#include "server/allocator.h"
#include "wlr.h"

namespace umbriel {

  DisplayGpuAllocators::~DisplayGpuAllocators() { destroyAll(); }

  wlr_allocator* DisplayGpuAllocators::get(wlr_backend* outputBackend, wlr_allocator* primary, wlr_renderer* renderer) {
    if (const auto it = m_entries.find(outputBackend); it != m_entries.end()) {
      return it->second->allocator;
    }
    wlr_allocator* allocator = createDisplayGpuAllocator(outputBackend, primary, renderer);
    if (allocator == nullptr) {
      return nullptr;
    }
    auto entry = std::make_unique<Entry>();
    entry->owner = this;
    entry->backend = outputBackend;
    entry->allocator = allocator;
    entry->backendDestroy.notify = onBackendDestroy;
    wl_signal_add(&outputBackend->events.destroy, &entry->backendDestroy);
    m_entries.emplace(outputBackend, std::move(entry));
    return allocator;
  }

  std::vector<wlr_allocator*> DisplayGpuAllocators::release() {
    std::vector<wlr_allocator*> allocators;
    allocators.reserve(m_entries.size());
    for (const auto& [backend, entry] : m_entries) {
      wl_list_remove(&entry->backendDestroy.link);
      allocators.push_back(entry->allocator);
    }
    m_entries.clear();
    return allocators;
  }

  void DisplayGpuAllocators::destroyAll() {
    for (wlr_allocator* allocator : release()) {
      wlr_allocator_destroy(allocator);
    }
  }

  void DisplayGpuAllocators::onBackendDestroy(wl_listener* listener, void* /*data*/) {
    Entry* entry = nullptr;
    entry = wl_container_of(listener, entry, backendDestroy);
    wl_list_remove(&entry->backendDestroy.link);
    wlr_allocator* allocator = entry->allocator;
    // Erasing frees the entry; nothing below may touch it.
    entry->owner->m_entries.erase(entry->backend);
    wlr_allocator_destroy(allocator);
  }

} // namespace umbriel
