#pragma once

#include "core/animatable.h"
#include "core/animated_value.h"

extern "C" {
#include <wlr/util/box.h>
}

#include <cstdint>

struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {

  class AnimationClock;
  class DesktopOutput;

  // Animated drop-target indicator: a rounded rect that fades in on appear and morphs between target boxes. Hiding is
  // immediate, so the hint never lingers over the window a released drag settles into. Alpha and geometry are written
  // only from tickAnimations (plus snap points), never ad hoc.
  class HintRect : public Animatable {
  public:
    HintRect(AnimationClock& clock, wlr_scene_tree* parent);
    ~HintRect() override;
    HintRect(const HintRect&) = delete;
    HintRect& operator=(const HintRect&) = delete;

    // `box` in parent-tree coordinates. A zero-sized box hides the hint.
    void show(DesktopOutput* output, const wlr_box& box, int cornerRadius);
    void hideImmediate();
    // Hides the hint when it is on `output`, which is going away.
    void forgetOutput(const DesktopOutput& output);
    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    bool animatesOn(const DesktopOutput* output) const override { return m_output == output; }
    DesktopOutput* output() const { return m_output; }

  private:
    void ensureScene();
    void retargetGeometry(const wlr_box& box);
    void applyState();

    AnimationClock& m_clock;
    wlr_scene_tree* m_parent = nullptr;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_rect* m_rect = nullptr;
    DesktopOutput* m_output = nullptr;
    AnimatedValue m_alpha;
    AnimatedValue m_x;
    AnimatedValue m_y;
    AnimatedValue m_w;
    AnimatedValue m_h;
    wlr_box m_targetBox{};
    bool m_visible = false;
  };

} // namespace umbriel
