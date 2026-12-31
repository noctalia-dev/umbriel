#pragma once

#include "core/animatable.h"
#include "core/animated_value.h"

struct wlr_box;

namespace umbriel {

  class DesktopOutput;

  // Screen magnifier for one output. The frame is enlarged about the pointer, so the content under the pointer stays
  // under it and input needs no remapping. Software cursors are forced while zoomed so the cursor is enlarged too.
  class OutputZoom : public Animatable {
  public:
    // The owner registers it with the animation clock.
    explicit OutputZoom(const DesktopOutput& output) : m_output(&output) {}

    // Multiplies the target factor by the zoom step: `direction` > 0 zooms in, < 0 out. Zooming in from unzoomed
    // centres on (lx, ly) when it lies on this output.
    void step(int direction, double lx, double ly);
    // Sets the zoom factor directly for a continuous gesture, without the step animation. Clamped to the same range as
    // step(). Starting from unzoomed centres on (lx, ly) when it lies on this output.
    void setZoom(double factor, double lx, double ly);
    void reset();
    void pointerMoved(double lx, double ly);
    double target() const { return m_factor.target(); }
    bool zoomed() const { return m_factor.current() > 1.0 || m_factor.target() > 1.0; }

    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override { return m_factor.animating(); }
    bool animatesOn(const DesktopOutput* output) const override;

  private:
    void retarget(double factor, double lx, double ly);
    void apply();
    void animateTo(double factor);
    // Starting from unzoomed: centres on (lx, ly) when it lies on this output, else on the output.
    void centerIfUnzoomed(double lx, double ly);
    void focus(const wlr_box& box, double lx, double ly);

    const DesktopOutput* m_output;
    AnimatedValue m_factor{1.0};
    // Focus normalized over the output, so layout moves and mode changes keep it on screen.
    double m_u = 0.5;
    double m_v = 0.5;
    bool m_softwareCursors = false;
  };

} // namespace umbriel
