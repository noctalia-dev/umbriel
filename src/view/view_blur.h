#pragma once

#include "core/animated_value.h"
#include "scene/surface_blur.h"

extern "C" {
#include <pixman.h>
}

struct wlr_surface;

namespace umbriel {

  class BackgroundEffectManager;
  class EffectRegistry;
  class View;
  struct ResolvedWindowRule;
  struct RuleFade;

  // The blur behind a window: what its rules and its client ask for, and how far it has faded in.
  class ViewBlur {
  public:
    ViewBlur(View& view, EffectRegistry& effects, BackgroundEffectManager& backgroundEffects);
    ~ViewBlur();

    ViewBlur(const ViewBlur&) = delete;
    ViewBlur& operator=(const ViewBlur&) = delete;

    SurfaceBlurOptions options() const;
    void update();
    void update(int contentWidth, int contentHeight);
    // Picks up a committed ext_background_effect_v1 request for the root surface. Subsurfaces keep their own owners,
    // and popups have theirs, so only the root surface is tracked here.
    void syncClient(wlr_surface* surface);
    float alpha() const;
    // Blur alpha that also counts a client's ext_background_effect_v1 request, which opts in without a rule.
    float surfaceAlpha() const;
    void followRule(const ResolvedWindowRule& rule, const RuleFade& fade);
    bool tick(double nowMsec) { return m_ruleBlur.tick(nowMsec); }
    bool fading() const { return m_ruleBlur.animating(); }
    void settle() { m_ruleBlur.snap(m_ruleBlur.target()); }
    void windowUnmapped() { m_ruleBlur.snap(0.0); }

  private:
    View& m_view;
    EffectRegistry& m_effectRegistry;
    BackgroundEffectManager& m_backgroundEffects;

    AnimatedValue m_ruleBlur{0.0};
    bool m_clientRequested = false;
    pixman_region32_t m_clientRegion{};
  };

} // namespace umbriel
