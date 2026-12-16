#pragma once

struct wlr_allocator;
struct wlr_backend;
struct wlr_renderer;

namespace umbriel {

  wlr_allocator* createAllocator(wlr_backend* backend, wlr_renderer* renderer);

  // For an output on a secondary GPU: buffers the renderer reaches only through
  // readback come from the output's GPU, everything else from `primary`, which
  // the returned allocator does not own. Without a DMA-BUF allocator on the
  // output's GPU, readback allocations fail rather than fall back to `primary`.
  wlr_allocator* createDisplayGpuAllocator(wlr_backend* outputBackend, wlr_allocator* primary, wlr_renderer* renderer);

} // namespace umbriel
