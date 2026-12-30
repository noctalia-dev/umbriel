#include "overview/zoom.h"

#include "config/config.h"
#include "core/easing.h"

namespace umbriel {

  namespace {
    // Progress over which the desktop's shadows and pinned windows fade, starting from the desktop.
    constexpr double kDesktopChromeFade = 0.1;
  } // namespace

  double OverviewZoom::settled() { return std::clamp(config().overview.zoom, 0.1, 0.75); }

  float OverviewZoom::desktopChromeAlpha() const {
    return static_cast<float>(std::clamp(1.0 - m_progress / kDesktopChromeFade, 0.0, 1.0));
  }

  void OverviewZoom::begin() {
    reset();
    m_phase = Phase::Open;
  }

  void OverviewZoom::reset() {
    m_phase = Phase::Closed;
    m_progress = 0;
    m_target = 0;
    m_motion.snap(0.0);
  }

  void OverviewZoom::follow(double progress) {
    m_motion.snap(0.0);
    m_progress = progress;
    m_target = progress;
  }

  bool OverviewZoom::travel(double target, double velocity, uint64_t nowMsec) {
    m_target = target;
    m_from = m_progress;
    const auto& animation = config().animation;
    const auto& overview = animation.overview;
    if (!animation.enabled || !overview.enabled) {
      m_motion.snap(1.0);
      m_progress = target;
      return false;
    }
    m_motion.snap(0.0);
    if (overview.curve.easing == Easing::Spring) {
      // Physics mode, so the tail can end once it no longer moves a pixel. The zoom runs the span from where the
      // gesture left off to the target, so a release speed given in progress per second is that speed over this span.
      m_motion.settleSpring(1.0, overview.curve.spring, span() != 0.0 ? velocity / span() : 0.0);
    } else {
      m_motion.retarget(1.0, overview.durationMs, overview.curve);
    }
    // A gesture release hands over mid-motion. Starting the clock at the release, not at the next tick, keeps that tick
    // from repeating the last gesture frame.
    m_motion.seedStartMsec(static_cast<double>(nowMsec));
    return true;
  }

  bool OverviewZoom::tick(double nowMsec) {
    if (!m_motion.tick(nowMsec)) {
      return false;
    }
    m_progress = m_from + span() * m_motion.current();
    return true;
  }

  void OverviewZoom::finishSpringTail(double pixelsPerUnit) {
    if (m_motion.finishSpringTail(pixelsPerUnit)) {
      m_progress = m_from + span() * m_motion.current();
    }
  }

} // namespace umbriel
