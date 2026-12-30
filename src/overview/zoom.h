#pragma once

#include "core/animated_value.h"

#include <algorithm>
#include <cstdint>

namespace umbriel {

  // How far the overview is open, and its motion between the desktop and the settled layout.
  class OverviewZoom {
  public:
    enum class Phase : uint8_t {
      Closed,
      Open, // open or opening: edits apply
      Closing,
    };

    // The scale previews rest at once open. Gesture travel maps onto the settled layout, so it must not depend on how
    // far the zoom has come.
    static double settled();

    // Open, opening, or zooming back in.
    bool active() const { return m_phase != Phase::Closed; }
    bool open() const { return m_phase == Phase::Open; }
    bool closing() const { return m_phase == Phase::Closing; }

    // 0 on the desktop, 1 settled. Overshooting curves and swipes pushed past either end leave that range.
    double progress() const { return m_progress; }
    // The progress within its range, for opacities, which the scene asserts.
    double level() const { return std::clamp(m_progress, 0.0, 1.0); }
    double target() const { return m_target; }
    // Preview scale for the current progress.
    double scale() const { return 1.0 - m_progress * (1.0 - settled()); }
    // How much of the desktop's own chrome (window shadows, pinned windows) shows: 1 at rest on the desktop, fading to
    // 0 over the first stretch of the open, so a close brings it back while the zoom is still settling.
    float desktopChromeAlpha() const;
    // Progress the running motion covers, signed.
    double span() const { return m_target - m_from; }
    const AnimatedValue& motion() const { return m_motion; }
    bool springing() const { return m_motion.animating() && m_motion.curve().easing == Easing::Spring; }

    // Opens at the desktop end, at rest.
    void begin();
    void setClosing(bool closing) { m_phase = closing ? Phase::Closing : Phase::Open; }
    void reset();
    // Holds the progress where a swipe has it.
    void follow(double progress);
    // Moves to `target`, starting at `velocity` in progress per second when a gesture left that speed. Returns false
    // when animations are off and the target was taken at once.
    [[nodiscard]] bool travel(double target, double velocity, uint64_t nowMsec);
    bool tick(double nowMsec);
    // Ends the spring once its remaining motion moves nothing a pixel, with `pixelsPerUnit` the most any visible pixel
    // moves over the whole travel.
    void finishSpringTail(double pixelsPerUnit);

  private:
    Phase m_phase = Phase::Closed;
    double m_progress = 0;
    double m_target = 0;
    double m_from = 0;
    // 0 to 1 over the travel from m_from to m_target.
    AnimatedValue m_motion;
  };

} // namespace umbriel
