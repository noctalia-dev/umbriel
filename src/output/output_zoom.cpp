#include "output/output_zoom.h"

#include "config/config.h"
#include "output/output.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

// clang-format off
#include <algorithm>
#include "wlr.h"
// clang-format on

namespace umbriel {

  namespace {
    constexpr double kStep = 1.25;
    constexpr double kMaxFactor = 16.0;
    constexpr int kDurationMs = 150;
  } // namespace

  void OutputZoom::step(int direction, double lx, double ly) {
    const double factor = direction > 0 ? m_factor.target() * kStep : m_factor.target() / kStep;
    // Snap to unzoomed once a step out lands within rounding of it.
    retarget(factor < 1.0 + 1e-3 ? 1.0 : std::min(factor, kMaxFactor), lx, ly);
  }

  void OutputZoom::setZoom(double factor, double lx, double ly) {
    const double target = std::clamp(factor, 1.0, kMaxFactor);
    if (target == m_factor.target()) {
      return;
    }
    if (m_factor.current() <= 1.0 && target > 1.0) {
      // Starting from unzoomed: centre on the pointer when it is here, else on the output.
      const wlr_box box = m_output->layoutBox();
      if (wlr_box_contains_point(&box, lx, ly)) {
        focus(box, lx, ly);
      } else {
        m_u = 0.5;
        m_v = 0.5;
      }
    }
    m_factor.snap(target);
    apply();
  }

  void OutputZoom::reset() {
    if (m_factor.target() > 1.0) {
      animateTo(1.0);
    }
  }

  void OutputZoom::retarget(double factor, double lx, double ly) {
    if (factor == m_factor.target()) {
      return;
    }
    if (m_factor.current() <= 1.0) {
      // Starting from unzoomed: centre on the pointer when it is here, else on the output.
      const wlr_box box = m_output->layoutBox();
      if (wlr_box_contains_point(&box, lx, ly)) {
        focus(box, lx, ly);
      } else {
        m_u = 0.5;
        m_v = 0.5;
      }
    }
    animateTo(factor);
  }

  void OutputZoom::animateTo(double factor) {
    if (!config().animation.enabled) {
      m_factor.snap(factor);
      apply();
      return;
    }
    m_factor.retarget(factor, kDurationMs, Easing::EaseOutCubic);
    wlr_output_schedule_frame(m_output->wlr());
  }

  void OutputZoom::pointerMoved(double lx, double ly) {
    const wlr_box box = m_output->layoutBox();
    if (m_factor.current() <= 1.0 || !wlr_box_contains_point(&box, lx, ly)) {
      return;
    }
    focus(box, lx, ly);
    apply();
  }

  void OutputZoom::focus(const wlr_box& box, double lx, double ly) {
    m_u = (lx - box.x) / box.width;
    m_v = (ly - box.y) / box.height;
  }

  bool OutputZoom::tickAnimations(double nowMsec) {
    if (m_factor.tick(nowMsec)) {
      apply();
    }
    return m_factor.animating();
  }

  void OutputZoom::apply() {
    const double factor = m_factor.current();
    const bool zoomed = factor > 1.0;
    if (zoomed != m_softwareCursors) {
      m_softwareCursors = zoomed;
      wlr_output_lock_software_cursors(m_output->wlr(), zoomed);
    }
    wlr_scene_output_set_zoom(m_output->sceneOutput(), factor, m_u, m_v);
  }

} // namespace umbriel
