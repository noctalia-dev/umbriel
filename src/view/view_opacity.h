#pragma once

#include "core/animated_value.h"

#include <optional>

namespace umbriel {

  class AnimationClock;
  class Overview;
  class View;
  struct ResolvedWindowRule;
  struct RuleFade;
  struct ViewServices;

  // Every factor of a window's opacity: its rule or an action's override, the lifecycle fade, a drag and the overview.
  class ViewOpacity {
  public:
    ViewOpacity(View& view, const ViewServices& services);

    ViewOpacity(const ViewOpacity&) = delete;
    ViewOpacity& operator=(const ViewOpacity&) = delete;

    void updateDimBehind();
    // Opacity multiplier the overview applies to windows it leaves on screen (pinned ones) while it opens and closes.
    void setOverviewOpacity(float opacity);
    // Runtime opacity override actions (window-set-opacity / window-modify-opacity).
    void setOverride(double opacity);
    void modifyOverride(double delta);
    void clearOverride();
    void setFadeAlpha(float alpha);
    // Re-apply compositor-owned opacity to surface buffers. With opaque_fullscreen, fullscreen bypasses window-rule
    // opacity, while fades, drag opacity, and client-provided alpha remain active.
    float effective() const;
    // effective() with the client's own opacity.
    float surface() const;
    // A fullscreen window in this state hides everything behind it: it draws over the backdrop and skips blur. Without
    // opaque_fullscreen, rule opacity below 1, client alpha below 1, or an opaque region short of the window geometry
    // lets the desktop show through instead.
    bool fullscreenOpaque() const;
    void apply();
    float fadeAlpha() const { return m_fadeAlpha; }
    // The opacity the rules select, or an action set.
    double selected() const { return m_rule.target(); }
    void open(const ResolvedWindowRule& rule);
    void followRule(const ResolvedWindowRule& rule, const RuleFade& fade);
    // True when the rule opacity moved; refresh() then shows it.
    bool tick(double nowMsec);
    bool fading() const { return m_rule.animating(); }
    void settle() { m_rule.snap(m_rule.target()); }
    void windowUnmapped();
    // Pushes the current factors to surfaces, borders, shadow and shade.
    void reapply() { setFadeAlpha(m_fadeAlpha); }
    // reapply(), with what depends on whether the window hides what is behind it.
    void refresh();
    float overviewOpacity() const { return m_overviewOpacity; }

  private:
    void retarget(double target);

    View& m_view;
    AnimationClock& m_clock;
    Overview& m_overview;

    float m_fadeAlpha = 1.0F;
    AnimatedValue m_rule{1.0};
    std::optional<double> m_override;
    float m_overviewOpacity = 1.0F;
  };

} // namespace umbriel
