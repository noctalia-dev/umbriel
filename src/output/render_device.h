#pragma once

#include "output/display_gpu_allocators.h"

#include <vector>

struct wlr_allocator;
struct wlr_compositor;
struct wlr_output;
struct wlr_renderer;

namespace umbriel {

  // The renderer everything is drawn with and the allocators its buffers come from. They are replaced together when the
  // GPU context is lost.
  class RenderDevice {
  public:
    // The renderer and allocators that were replaced. They live until this goes, so that whatever cached their
    // resources can be rebound first.
    class Retired {
    public:
      Retired(wlr_renderer* renderer, wlr_allocator* allocator, std::vector<wlr_allocator*> displayGpuAllocators);
      ~Retired();

      Retired(const Retired&) = delete;
      Retired& operator=(const Retired&) = delete;

    private:
      wlr_renderer* m_renderer;
      wlr_allocator* m_allocator;
      std::vector<wlr_allocator*> m_displayGpuAllocators;
    };

    RenderDevice() = default;
    ~RenderDevice() { destroy(); }

    RenderDevice(const RenderDevice&) = delete;
    RenderDevice& operator=(const RenderDevice&) = delete;

    // Takes ownership of both.
    void open(wlr_renderer* renderer, wlr_allocator* allocator);
    [[nodiscard]] Retired replace(wlr_renderer* renderer, wlr_allocator* allocator);
    void destroy();

    wlr_renderer* renderer() const { return m_renderer; }
    wlr_allocator* allocator() const { return m_allocator; }

    // The compositor whose client buffers this device imports.
    void attachCompositor(wlr_compositor* compositor) { m_compositor = compositor; }
    // Binds the output to the renderer and the allocator its GPU needs.
    void initOutput(wlr_output& output);

  private:
    wlr_renderer* m_renderer = nullptr;
    wlr_allocator* m_allocator = nullptr;
    wlr_compositor* m_compositor = nullptr;
    DisplayGpuAllocators m_displayGpuAllocators;
  };

} // namespace umbriel
