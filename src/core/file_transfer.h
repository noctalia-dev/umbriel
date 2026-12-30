#pragma once

namespace umbriel {
  // Copies all of `source` to `destination` from the start, leaving the file offset of `source` alone, so several
  // readers can share one descriptor. Gives up on a destination that takes nothing for five seconds.
  [[nodiscard]] bool sendFile(int source, int destination);
} // namespace umbriel
