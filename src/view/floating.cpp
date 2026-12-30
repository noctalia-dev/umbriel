#include "view/floating.h"

#include <cmath>
#include <limits>
#include <utility>

namespace umbriel {

  FloatingPoint
  remainingOrigin(const wlr_box& area, int width, int height, std::span<const wlr_box> taken, const wlr_box& output) {
    const auto overlapLength = [](int start, int length, int otherStart, int otherLength) {
      const int64_t end = std::min(int64_t{start} + length, int64_t{otherStart} + otherLength);
      return std::max(int64_t{0}, end - std::max(start, otherStart));
    };
    const auto overlap = [&](FloatingPoint origin, uint64_t limit) {
      uint64_t total = 0;
      for (const auto& other : taken) {
        total += overlapLength(origin.x, width, other.x, other.width)
            * overlapLength(origin.y, height, other.y, other.height);
        if (total > limit) {
          break;
        }
      }
      return total;
    };

    const FloatingPoint center = centeredOrigin(area, width, height);
    const uint64_t centerOverlap = overlap(center, std::numeric_limits<uint64_t>::max());
    if (centerOverlap == 0) {
      return center;
    }

    const auto sampleCount = [](int extent, int reference, int slack) {
      const int scaled = static_cast<int>((int64_t{extent} * 9 + reference / 2) / reference);
      return static_cast<int>(std::min(int64_t{std::max(3, scaled)}, int64_t{slack} + 1));
    };
    const auto sampleOffset = [](int index, int count, int slack) {
      const int intervals = count - 1;
      return intervals == 0 ? 0 : static_cast<int>((int64_t{slack} * index + intervals / 2) / intervals);
    };
    const int slackX = area.width - width;
    const int slackY = area.height - height;
    const bool portrait = output.height > output.width;
    const int columns = sampleCount(output.width, portrait ? 1080 : 1920, slackX);
    const int rows = sampleCount(output.height, portrait ? 1920 : 1080, slackY);
    FloatingPoint best = center;
    std::pair<uint64_t, int64_t> bestScore{centerOverlap, 0};
    for (int row = 0; row < rows; ++row) {
      for (int column = 0; column < columns; ++column) {
        const FloatingPoint candidate{
            area.x + sampleOffset(column, columns, slackX), area.y + sampleOffset(row, rows, slackY)
        };
        const uint64_t candidateOverlap = overlap(candidate, bestScore.first);
        const int64_t dx = int64_t{candidate.x} - center.x;
        const int64_t dy = int64_t{candidate.y} - center.y;
        // Equal scores keep the first candidate in row-major order.
        const auto score = std::pair{candidateOverlap, dx * dx + dy * dy};
        if (score < bestScore) {
          best = candidate;
          bestScore = score;
        }
      }
    }
    return best;
  }

  void FloatingMemory::rememberPositionFraction(FloatingPoint origin, const wlr_box& usable) {
    if (usable.width <= 0 || usable.height <= 0) {
      return;
    }
    m_posFrac = {{
        static_cast<double>(origin.x - usable.x) / usable.width,
        static_cast<double>(origin.y - usable.y) / usable.height,
    }};
  }

  std::optional<FloatingPoint> FloatingMemory::restoredOrigin(const wlr_box& usable) const {
    if (!m_posFrac || usable.width <= 0 || usable.height <= 0) {
      return std::nullopt;
    }
    return FloatingPoint{
        .x = usable.x + static_cast<int>(std::lround((*m_posFrac)[0] * usable.width)),
        .y = usable.y + static_cast<int>(std::lround((*m_posFrac)[1] * usable.height)),
    };
  }

  bool FloatingSizeRequest::retireSizeRequestIfSettled(uint32_t committedSerial) {
    if (!m_sizeRequestSerial) {
      return true;
    }
    if (!serialSettled(committedSerial, *m_sizeRequestSerial)) {
      return false;
    }
    m_sizeRequestSerial.reset();
    m_pendingSize.reset();
    // A resize still under the pointer keeps its anchor: more configures are coming.
    if (!m_resizeActive) {
      clearAnchor();
    }
    return true;
  }

  void FloatingSizeRequest::beginResize(const wlr_box& anchor, uint32_t edges, FloatingResizeMode mode) {
    m_resizeMode = mode;
    m_anchor = anchor;
    m_edges = edges;
    m_resizeActive = true;
  }

  void FloatingSizeRequest::endResize() {
    m_resizeActive = false;
    // Drop the anchor only if nothing is still in flight; otherwise the last
    // configure's commit needs it to place the window.
    if (!m_sizeRequestSerial) {
      clearAnchor();
    }
  }

  void FloatingSizeRequest::clearAnchor() {
    m_anchor.reset();
    m_edges = 0;
    m_resizeMode = FloatingResizeMode::Edges;
  }

} // namespace umbriel
