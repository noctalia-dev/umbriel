#include "output/output_zoom.h"

#include "config/config.h"
#include "core/easing.h"
#include "scene/desktop_output.h"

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

    // Snaps to unzoomed within rounding of it, so a zoom that looks off is off.
    double limitFactor(double factor) { return factor < 1.0 + 1e-3 ? 1.0 : std::min(factor, kMaxFactor); }
  } // namespace

  void OutputZoom::step(int direction, double lx, double ly) {
    const double factor = direction > 0 ? m_factor.target() * kStep : m_factor.target() / kStep;
    retarget(limitFactor(factor), lx, ly);
  }

  void OutputZoom::setZoom(double factor, double lx, double ly) {
    const double target = limitFactor(factor);
    if (target == m_factor.target()) {
      return;
    }
    centerIfUnzoomed(lx, ly);
    m_factor.snap(target);
    apply();
  }

  bool OutputZoom::animatesOn(const DesktopOutput* output) const { return output == m_output; }

  void OutputZoom::reset() {
    if (m_factor.target() > 1.0) {
      animateTo(1.0);
    }
  }

  void OutputZoom::retarget(double factor, double lx, double ly) {
    if (factor == m_factor.target()) {
      return;
    }
    centerIfUnzoomed(lx, ly);
    animateTo(factor);
  }

  void OutputZoom::centerIfUnzoomed(double lx, double ly) {
    if (m_factor.current() > 1.0) {
      return;
    }
    const wlr_box box = m_output->layoutBox();
    if (wlr_box_contains_point(&box, lx, ly)) {
      focus(box, lx, ly);
    } else {
      m_u = 0.5;
      m_v = 0.5;
    }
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
