#pragma once

#include "output/direction.h"

#include <optional>

namespace umbriel {

  // The edge a pointer push points at, from the over-travel (requested minus clamped position). The horizontal axis
  // wins ties. No over-travel selects nothing.
  std::optional<OutputDirection> hotEdgeSide(double overX, double overY);

  // Counts over-travel along one edge and reports once per excursion when it reaches the resistance.
  class HotEdgeAccumulator {
  public:
    bool push(OutputDirection side, double amount, double resistance);
    void reset();

  private:
    std::optional<OutputDirection> m_side;
    double m_total = 0;
    bool m_latched = false;
  };

} // namespace umbriel
