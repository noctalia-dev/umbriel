#include "input/hot_edge.h"

#include <cmath>

namespace umbriel {

  std::optional<OutputDirection> hotEdgeSide(double overX, double overY) {
    if (overX != 0 && std::abs(overX) >= std::abs(overY)) {
      return overX > 0 ? OutputDirection::Right : OutputDirection::Left;
    }
    if (overY != 0) {
      return overY > 0 ? OutputDirection::Down : OutputDirection::Up;
    }
    return std::nullopt;
  }

  bool HotEdgeAccumulator::push(OutputDirection side, double amount, double resistance) {
    if (m_side != side) {
      reset();
      m_side = side;
    }
    m_total += amount;
    if (m_latched || m_total < resistance) {
      return false;
    }
    m_latched = true;
    return true;
  }

  void HotEdgeAccumulator::reset() {
    m_side.reset();
    m_total = 0;
    m_latched = false;
  }

} // namespace umbriel
