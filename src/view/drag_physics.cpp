#include "view/drag_physics.h"

#include <algorithm>
#include <cmath>

namespace umbriel {
  namespace {
    // The sheet's spring model is tuned through DragPhysics::Tuning
    // ([animation.windows_drag]); only the integration and stability
    // constants live here.
    constexpr double kStep = 1.0 / 240.0;
    // Below these the sheet reads as at rest, and settling ends the frame stream.
    constexpr float kSettledDisplacement = 0.25F;
    constexpr float kSettledVelocity = 2.5F;
    // A stall must also exceed this many output frame periods, so ordinary frames never settle at any refresh rate.
    constexpr double kStallCadenceMargin = 2.0;
    // A released sheet whose motion stays drained below the settle velocity is
    // snapped to rest after this quiet window, so degenerate tuning cannot
    // schedule frames forever on a static offset or a slow creep.
    constexpr double kReleasedQuietS = 0.25;
    // The most one tick integrates, in seconds, so a pause tolerated by a large settle threshold does not run its
    // whole gap at 240 Hz on the compositor thread.
    constexpr double kMaxCatchUpS = 1.0;
    // A pointer delta beyond this cannot come from real input; `move()` clamps to it so a single huge,
    // finite delta cannot overflow to inf before `constrain()` gets a chance to bound the result.
    constexpr float kMaxDelta = 1.0e6F;

    // Cubic Bernstein weights for the CPU displacement model.
    std::array<float, 4> bernstein(float t) {
      const float s = 1 - t;
      return {s * s * s, 3 * t * s * s, 3 * t * t * s, t * t * t};
    }

    float largestComponent(const DragPhysics::Sheet& sheet) {
      float largest = 0;
      for (const auto& point : sheet) {
        largest = std::max({largest, std::abs(point[0]), std::abs(point[1])});
      }
      return largest;
    }
  } // namespace

  void DragPhysics::begin(float width, float height, float grabX, float grabY, uint64_t transitionId, Tuning tuning) {
    // Non-finite input leaves the sheet untouched; a 0x0 window is valid (floored to 1x1).
    if (!std::isfinite(width) || !std::isfinite(height) || !std::isfinite(grabX) || !std::isfinite(grabY)) {
      return;
    }
    if (m_active) {
      m_tuning = tuning;
      m_grabbed = true;
      resize(width, height, grabX, grabY);
      return;
    }
    *this = DragPhysics{};
    m_tuning = tuning;
    m_width = std::max(width, 1.0F);
    m_height = std::max(height, 1.0F);
    m_transitionId = transitionId;
    m_grabbed = true;
    setGrab(grabX, grabY);
  }

  void DragPhysics::resize(float width, float height, float grabX, float grabY) {
    if (!std::isfinite(width) || !std::isfinite(height) || !std::isfinite(grabX) || !std::isfinite(grabY)) {
      return;
    }
    width = std::max(width, 1.0F);
    height = std::max(height, 1.0F);
    const float scale[2] = {width / m_width, height / m_height};
    for (int i = 0; i < kPoints; ++i) {
      for (int axis = 0; axis < 2; ++axis) {
        m_displacement[i][axis] *= scale[axis];
        m_velocity[i][axis] *= scale[axis];
      }
    }
    m_width = width;
    m_height = height;
    setGrab(grabX, grabY);
    constrain();
  }

  std::array<float, 2>
  DragPhysics::grabIn(float boxX, float boxY, float boxWidth, float boxHeight, double localX, double localY) {
    return {
        static_cast<float>((localX - boxX) / std::max(boxWidth, 1.0F)),
        static_cast<float>((localY - boxY) / std::max(boxHeight, 1.0F))
    };
  }

  void DragPhysics::setGrab(float grabX, float grabY) {
    // Bernstein weights pin the grab point on the bicubic surface; the shader
    // evaluates the same surface in the power basis, preserving the pin.
    const float u = std::clamp(grabX, 0.0F, 1.0F);
    const float v = std::clamp(grabY, 0.0F, 1.0F);
    const std::array<float, 4> horizontal = bernstein(u);
    const std::array<float, 4> vertical = bernstein(v);
    for (int i = 0; i < kPoints; ++i) {
      m_weights[i] = horizontal[i % 4] * vertical[i / 4];
    }
    // Pointer response falls off with distance from the grab, so a move loads the whole sheet; normalised
    // so the weighted sum at the grab point itself stays zero.
    const float x = u * 3, y = v * 3;
    float anchor = 0;
    for (int i = 0; i < kPoints; ++i) {
      const float dx = (static_cast<float>(i % 4) - x) / 3, dy = (static_cast<float>(i / 4) - y) / 3;
      m_drag[i] = std::exp(-(dx * dx + dy * dy) / 0.35F);
      anchor += m_weights[i] * m_drag[i];
    }
    for (int i = 0; i < kPoints; ++i) {
      m_drag[i] = 1 - m_drag[i] / anchor;
    }
  }

  void DragPhysics::constrain() {
    if (m_grabbed) {
      float sum = 0, position[2] = {0, 0}, velocity[2] = {0, 0};
      for (int i = 0; i < kPoints; ++i) {
        sum += m_weights[i] * m_weights[i];
        for (int axis = 0; axis < 2; ++axis) {
          position[axis] += m_weights[i] * m_displacement[i][axis];
          velocity[axis] += m_weights[i] * m_velocity[i][axis];
        }
      }
      // Pin the interpolated grab point exactly, even between grid vertices.
      for (int i = 0; i < kPoints; ++i) {
        for (int axis = 0; axis < 2; ++axis) {
          m_displacement[i][axis] -= m_weights[i] * position[axis] / sum;
          m_velocity[i][axis] -= m_weights[i] * velocity[axis] / sum;
        }
      }
    }
    // Bound each axis's adjacent-mass slope so the shader's inverse lookup stays a contraction (no folding),
    // then its excursion and speed. The pin is linear in each axis, so a per-axis scale keeps it exact.
    float ratio[2] = {1, 1};
    for (int axis = 0; axis < 2; ++axis) {
      float horizontal = 0, vertical = 0;
      const float extent = axis == 0 ? m_width : m_height;
      for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
          const int i = y * 4 + x;
          if (x < 3) {
            horizontal = std::max(horizontal, std::abs(m_displacement[i + 1][axis] - m_displacement[i][axis]));
          }
          if (y < 3) {
            vertical = std::max(vertical, std::abs(m_displacement[i + 4][axis] - m_displacement[i][axis]));
          }
        }
      }
      ratio[axis] = std::max(ratio[axis], 3 * (horizontal + vertical) / (extent * kContraction));
      const float maxDisplacement = std::min(m_tuning.maxDisplacementPx, extent / 5);
      for (int i = 0; i < kPoints; ++i) {
        ratio[axis] = std::max(ratio[axis], std::abs(m_displacement[i][axis]) / maxDisplacement);
        ratio[axis] = std::max(ratio[axis], std::abs(m_velocity[i][axis]) / kMaxVelocity);
      }
    }
    for (int axis = 0; axis < 2; ++axis) {
      if (ratio[axis] > 1) {
        for (auto& point : m_displacement) {
          point[axis] /= ratio[axis];
        }
        for (auto& point : m_velocity) {
          point[axis] /= ratio[axis];
        }
      }
    }
  }

  void DragPhysics::move(float dx, float dy) {
    if (!m_grabbed || !std::isfinite(dx) || !std::isfinite(dy) || (dx == 0 && dy == 0)) {
      return;
    }
    dx = std::clamp(dx, -kMaxDelta, kMaxDelta);
    dy = std::clamp(dy, -kMaxDelta, kMaxDelta);
    for (int i = 0; i < kPoints; ++i) {
      m_displacement[i][0] -= m_tuning.pointerResponse * dx * m_drag[i];
      m_displacement[i][1] -= m_tuning.pointerResponse * dy * m_drag[i];
    }
    constrain();
    m_active = true;
  }

  void DragPhysics::resizeLoad(float dw, float dh) {
    if (!m_grabbed || !std::isfinite(dw) || !std::isfinite(dh) || (dw == 0 && dh == 0)) {
      return;
    }
    dw = std::clamp(dw, -kMaxDelta, kMaxDelta);
    dh = std::clamp(dh, -kMaxDelta, kMaxDelta);
    for (int i = 0; i < kPoints; ++i) {
      // Half the growth on each side: a mass's load is signed by its offset from
      // the centre, so the two edges trail in opposite directions. The centre
      // itself (the grab for a layout feed) stays unloaded.
      const float sideX = static_cast<float>(i % 4) - 1.5F;
      const float sideY = static_cast<float>(i / 4) - 1.5F;
      m_displacement[i][0] -= m_tuning.pointerResponse
          * (dw / 2.0F)
          * (sideX < 0       ? -1.0F
                 : sideX > 0 ? 1.0F
                             : 0.0F)
          * m_drag[i];
      m_displacement[i][1] -= m_tuning.pointerResponse
          * (dh / 2.0F)
          * (sideY < 0       ? -1.0F
                 : sideY > 0 ? 1.0F
                             : 0.0F)
          * m_drag[i];
    }
    constrain();
    m_active = true;
  }

  void DragPhysics::release() {
    m_grabbed = false;
    m_slowS = 0;
  }

  bool DragPhysics::tick(double seconds, double cadenceS) {
    if (!m_active || !std::isfinite(seconds) || seconds <= 0) {
      return m_active;
    }
    // Frame-stall guard. `cadenceS` is the output's refresh period, not the previous tick's interval: the tick that
    // wakes a sheet covers a partial frame. Without a cadence (0) the tuned pause alone decides.
    const bool stalled =
        seconds > m_tuning.settleAfterPauseS && (cadenceS <= 0 || seconds > kStallCadenceMargin * cadenceS);
    if (stalled) {
      m_displacement = {};
      m_velocity = {};
      m_remainder = 0;
      m_active = false;
      m_slowS = 0;
      return false;
    }
    m_remainder += std::min(seconds, kMaxCatchUpS);
    while (m_remainder + 1e-12 >= kStep) {
      m_remainder -= kStep;
      Sheet acceleration{};
      for (int i = 0; i < kPoints; ++i) {
        const int neighbours[4] = {
            i % 4 > 0 ? i - 1 : -1, i % 4 < 3 ? i + 1 : -1, i >= 4 ? i - 4 : -1, i < 12 ? i + 4 : -1
        };
        for (int axis = 0; axis < 2; ++axis) {
          acceleration[i][axis] =
              -m_tuning.stiffness * m_displacement[i][axis] - m_tuning.damping * m_velocity[i][axis];
          for (const int n : neighbours) {
            if (n >= 0) {
              acceleration[i][axis] += m_tuning.coupling * (m_displacement[n][axis] - m_displacement[i][axis]);
            }
          }
        }
      }
      for (int i = 0; i < kPoints; ++i) {
        for (int axis = 0; axis < 2; ++axis) {
          m_velocity[i][axis] += acceleration[i][axis] * static_cast<float>(kStep);
          m_displacement[i][axis] += m_velocity[i][axis] * static_cast<float>(kStep);
        }
      }
      constrain();
      // Released-sheet quiet time counts per step, from the velocity actually
      // carried through the motion. Sampling only the end of a tick would let
      // a long frame that ends slow mid-ring credit its whole gap as quiet and
      // clear the deformation early.
      if (!m_grabbed) {
        m_slowS = maxVelocity() < kSettledVelocity ? m_slowS + kStep : 0.0;
      }
    }
    m_active = false;
    for (int i = 0; i < kPoints; ++i) {
      for (int axis = 0; axis < 2; ++axis) {
        m_active |= std::abs(m_displacement[i][axis]) > kSettledDisplacement
            || std::abs(m_velocity[i][axis]) > kSettledVelocity;
      }
    }
    if (!m_active) {
      m_displacement = {};
      m_velocity = {};
      m_remainder = 0;
      m_slowS = 0;
    } else if (m_grabbed) {
      m_slowS = 0;
    } else if (m_slowS > kReleasedQuietS) {
      // A released sheet must end: after a whole quiet window below the settle velocity, snap the remaining
      // deformation away so degenerate tuning cannot keep scheduling frames. Only quiet steps accumulate, so a
      // ringing wobble's brief turning points do not trigger it.
      m_displacement = {};
      m_velocity = {};
      m_remainder = 0;
      m_active = false;
      m_slowS = 0;
    }
    return m_active;
  }

  DragPhysics::Sheet DragPhysics::normalizedDisplacement() const {
    Sheet sheet{};
    for (int i = 0; i < kPoints; ++i) {
      sheet[i][0] = m_displacement[i][0] / m_width;
      sheet[i][1] = m_displacement[i][1] / m_height;
    }
    return sheet;
  }

  DragPhysics::Sheet DragPhysics::normalizedPolynomial() const {
    Sheet sheet = normalizedDisplacement();
    // Bernstein to power coefficients along x for each row, then along y for each column.
    const auto convert = [](Sheet& values, int start, int stride) {
      for (int axis = 0; axis < 2; ++axis) {
        const float a = values[start][axis];
        const float b = values[start + stride][axis];
        const float c = values[start + 2 * stride][axis];
        const float d = values[start + 3 * stride][axis];
        values[start + stride][axis] = 3.0F * (b - a);
        values[start + 2 * stride][axis] = 3.0F * (c - 2.0F * b + a);
        values[start + 3 * stride][axis] = d - 3.0F * c + 3.0F * b - a;
      }
    };
    for (int row = 0; row < 4; ++row) {
      convert(sheet, row * 4, 1);
    }
    for (int column = 0; column < 4; ++column) {
      convert(sheet, column, 4);
    }
    return sheet;
  }

  std::array<float, 2> DragPhysics::displacementAt(float u, float v) const {
    const std::array<float, 4> horizontal = bernstein(std::clamp(u, 0.0F, 1.0F));
    const std::array<float, 4> vertical = bernstein(std::clamp(v, 0.0F, 1.0F));
    std::array<float, 2> displacement{};
    for (int i = 0; i < kPoints; ++i) {
      const float weight = horizontal[i % 4] * vertical[i / 4];
      displacement[0] += weight * m_displacement[i][0];
      displacement[1] += weight * m_displacement[i][1];
    }
    return displacement;
  }

  float DragPhysics::displacementBound() const {
    return std::min(m_tuning.maxDisplacementPx, std::max(m_width, m_height) / 5);
  }

  float DragPhysics::maxDisplacement() const { return largestComponent(m_displacement); }

  float DragPhysics::maxVelocity() const { return largestComponent(m_velocity); }

} // namespace umbriel
