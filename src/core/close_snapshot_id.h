#pragma once

#include <cstdint>

namespace umbriel {

  // Identifies a CloseSnapshot for as long as it fades; 0 is never assigned.
  using CloseSnapshotId = uint64_t;
  constexpr CloseSnapshotId kInvalidCloseSnapshot = 0;

} // namespace umbriel
