#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

namespace umbriel {
  enum class DragScrollOwner : uint8_t { Idle, Edge, Finger, Wheel };
  struct DragNavigation {
    static double edgeVelocity(double position, double origin, double extent, double triggerZone, double maxSpeed) {
      if (extent <= 0 || triggerZone <= 0 || position < origin || position >= origin + extent) {
        return 0;
      }
      // The last reachable logical pixel and its fractional remainder share peak speed.
      const double start = position - origin;
      const double end = std::max(0.0, extent - 1.0 - start);
      if (start == end) {
        return 0;
      }
      const double zone = std::min(triggerZone, extent / 2.0);
      const double proximity = std::clamp(1.0 - std::min(start, end) / zone, 0.0, 1.0);
      return (start < end ? -maxSpeed : maxSpeed) * proximity * proximity;
    }

    static bool canAdvanceEdge(DragScrollOwner owner, uint32_t elapsedMs, uint32_t delayMs) {
      return owner == DragScrollOwner::Edge || (owner == DragScrollOwner::Idle && elapsedMs >= delayMs);
    }
    static double nextSnap(double current, int sign, std::span<const double> stops) {
      double next = current;
      for (double stop : stops) {
        if ((stop - current) * sign > 1e-6 && (next == current || (stop - next) * sign < 0)) {
          next = stop;
        }
      }
      return next;
    }
  };
} // namespace umbriel
