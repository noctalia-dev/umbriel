#include "input/hot_edge.h"

#include <cmath>

namespace umbriel {

  std::optional<OutputDirection> hotEdgeSide(double dx, double dy, double overX, double overY) {
    if (std::abs(dx) >= std::abs(dy)) {
      if (overX == 0) {
        return std::nullopt;
      }
      return overX > 0 ? OutputDirection::Right : OutputDirection::Left;
    }
    if (overY == 0) {
      return std::nullopt;
    }
    return overY > 0 ? OutputDirection::Down : OutputDirection::Up;
  }

  void HotEdgeAccumulator::release(double dx, double dy, double overX, double overY) {
    const auto releaseAxis = [this](double delta, double over, OutputDirection low, OutputDirection high) {
      if (delta == 0 && over == 0) {
        return;
      }
      if (over >= 0) {
        reset(low);
      }
      if (over <= 0) {
        reset(high);
      }
    };
    releaseAxis(dx, overX, OutputDirection::Left, OutputDirection::Right);
    releaseAxis(dy, overY, OutputDirection::Up, OutputDirection::Down);
  }

  bool HotEdgeAccumulator::push(OutputDirection side, double amount, double resistance) {
    Edge& edge = m_edges[static_cast<size_t>(side)];
    edge.total += amount;
    if (edge.latched || edge.total < resistance) {
      return false;
    }
    edge.latched = true;
    return true;
  }

  void HotEdgeAccumulator::reset(OutputDirection side) { m_edges[static_cast<size_t>(side)] = {}; }

  void HotEdgeAccumulator::reset() { m_edges = {}; }

} // namespace umbriel
