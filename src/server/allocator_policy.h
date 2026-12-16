#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

namespace umbriel {

  struct AlignedBufferLayout {
    int stride = 0;
    int allocHeight = 0;
    std::size_t size = 0;
    bool operator==(const AlignedBufferLayout&) const = default;
  };

  // llvmpipe reads rows with aligned SIMD loads and in 4-row blocks, so pad stride and height to 64 and the total to a
  // whole page.
  AlignedBufferLayout alignedBufferLayout(int minStride, int height, long pageSize);

  // The custom aligned udmabuf allocator replaces wlroots's built-in udmabuf allocator,
  // which is only selected on the software rendering path when neither the backend nor the
  // renderer has a DRM device file descriptor.
  bool wantsAlignedSoftwareAllocator(int backendDrmFd, int rendererDrmFd);

  // A buffer belongs on the display GPU when the renderer can reach none of the
  // requested layouts without reading pixels back.
  bool allocatesOnDisplayGpu(std::span<const uint64_t> modifiers, const std::function<bool(uint64_t)>& needsReadback);

} // namespace umbriel
