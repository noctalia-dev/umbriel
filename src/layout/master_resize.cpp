#include "layout/master_resize.h"

#include <algorithm>

namespace umbriel {

  void MasterResizeGrab::applyDelta(double dx, double dy, const wlr_box& /*usable*/) {
    if (m_split.fraction != nullptr && m_split.span > 0.0) {
      *m_split.fraction = std::clamp(m_split.start + m_split.sign * dx / m_split.span, 0.1, 0.9);
    }
    const double pairHeight = m_rows.upperHeight + m_rows.lowerHeight;
    if (m_rows.area != nullptr
        && m_rows.upper >= 0
        && static_cast<size_t>(m_rows.upper + 1) < m_rows.area->weights.size()
        && pairHeight > 0.0) {
      const double ratio = std::clamp((m_rows.upperHeight + dy) / pairHeight, 0.05, 0.95);
      m_rows.area->weights[static_cast<size_t>(m_rows.upper)] = m_rows.weightSum * ratio;
      m_rows.area->weights[static_cast<size_t>(m_rows.upper + 1)] = m_rows.weightSum * (1.0 - ratio);
    }
  }

} // namespace umbriel
