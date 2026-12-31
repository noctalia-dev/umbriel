#include "output/render_device.h"

#include "core/log.h"
#include "wlr.h"

extern "C" {
#if UMBRIEL_HAS_DRM_BACKEND
#include <wlr/backend/drm.h>
#endif
}

#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");
  } // namespace

  RenderDevice::Retired::Retired(
      wlr_renderer* renderer, wlr_allocator* allocator, std::vector<wlr_allocator*> displayGpuAllocators
  )
      : m_renderer(renderer), m_allocator(allocator), m_displayGpuAllocators(std::move(displayGpuAllocators)) {}

  RenderDevice::Retired::~Retired() {
    for (wlr_allocator* allocator : m_displayGpuAllocators) {
      wlr_allocator_destroy(allocator);
    }
    wlr_allocator_destroy(m_allocator);
    wlr_renderer_destroy(m_renderer);
  }

  void RenderDevice::open(wlr_renderer* renderer, wlr_allocator* allocator) {
    m_renderer = renderer;
    m_allocator = allocator;
  }

  RenderDevice::Retired RenderDevice::replace(wlr_renderer* renderer, wlr_allocator* allocator) {
    wlr_renderer* oldRenderer = std::exchange(m_renderer, renderer);
    wlr_allocator* oldAllocator = std::exchange(m_allocator, allocator);
    // Clients' shm and dma-buf textures are imported again on their next attach.
    if (m_compositor != nullptr) {
      wlr_compositor_set_renderer(m_compositor, renderer);
    }
    return {oldRenderer, oldAllocator, m_displayGpuAllocators.release()};
  }

  void RenderDevice::destroy() {
    m_displayGpuAllocators.destroyAll();
    if (m_allocator != nullptr) {
      wlr_allocator_destroy(std::exchange(m_allocator, nullptr));
    }
    if (m_renderer != nullptr) {
      wlr_renderer_destroy(std::exchange(m_renderer, nullptr));
    }
  }

  void RenderDevice::initOutput(wlr_output& output) {
    wlr_allocator* allocator = m_allocator;
#if UMBRIEL_HAS_DRM_BACKEND
    // The display GPU may not be able to import a readback target allocated on the renderer's GPU.
    // Decided per GPU, not per output: a disabled output may have no CRTC to report its formats yet,
    // and the routing allocator sends only readback targets to the display GPU.
    if (wlr_output_is_drm(&output) && wlr_drm_backend_get_parent(output.backend) != nullptr) {
      allocator = m_displayGpuAllocators.get(output.backend, m_allocator, m_renderer);
      if (allocator == nullptr) {
        kLog.error("output '{}': failed to create its readback allocator", output.name);
        return;
      }
    }
#endif
    if (!wlr_output_init_render(&output, allocator, m_renderer)) {
      kLog.error("output '{}': failed to initialize rendering", output.name);
    }
  }

} // namespace umbriel
