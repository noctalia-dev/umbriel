#include "server/allocator_policy.h"

#include <algorithm>

namespace umbriel {

  namespace {
    constexpr int rowAlignment = 64;
    constexpr int heightAlignment = 64;

    constexpr int alignUp(int value, int alignment) { return (value + alignment - 1) & ~(alignment - 1); }
  } // namespace

  AlignedBufferLayout alignedBufferLayout(int minStride, int height, long pageSize) {
    AlignedBufferLayout layout;
    layout.stride = alignUp(minStride, rowAlignment);
    layout.allocHeight = alignUp(height, heightAlignment);
    layout.size = static_cast<std::size_t>(layout.stride) * static_cast<std::size_t>(layout.allocHeight);
    const auto page = static_cast<std::size_t>(pageSize);
    if (page > 0 && layout.size % page != 0) {
      layout.size += page - (layout.size % page);
    }
    return layout;
  }

  bool wantsAlignedSoftwareAllocator(int backendDrmFd, int rendererDrmFd) {
    return backendDrmFd < 0 && rendererDrmFd < 0;
  }

  bool allocatesOnDisplayGpu(std::span<const uint64_t> modifiers, const std::function<bool(uint64_t)>& needsReadback) {
    return !modifiers.empty() && std::ranges::all_of(modifiers, needsReadback);
  }

} // namespace umbriel
