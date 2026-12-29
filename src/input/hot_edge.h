#pragma once

#include "output/direction.h"

#include <array>
#include <optional>

namespace umbriel {

  // The edge one relative motion pushes against. `dx` and `dy` are the requested motion, `overX` and `overY` the part
  // of it the layout clamped away. The motion's dominant axis has to be the clamped one, so sliding along an edge
  // while leaning on it selects nothing. The horizontal axis wins ties.
  std::optional<OutputDirection> hotEdgeSide(double dx, double dy, double overX, double overY);

  // Counts over-travel per edge and reports once per excursion when an edge's total reaches the resistance. An edge
  // keeps its total and its latch until the pointer moves away from it.
  class HotEdgeAccumulator {
  public:
    // Forgets the edges a motion left. An axis that moved without being clamped is on neither of its edges, and a
    // clamped one is not on the opposite edge. An axis that did not move stays where it was.
    void release(double dx, double dy, double overX, double overY);
    bool push(OutputDirection side, double amount, double resistance);
    void reset(OutputDirection side);
    void reset();

  private:
    struct Edge {
      double total = 0;
      bool latched = false;
    };

    std::array<Edge, 4> m_edges;
  };

} // namespace umbriel
