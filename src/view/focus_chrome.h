#pragma once

#include "core/animated_color.h"
#include "core/animated_value.h"

#include <optional>

struct wlr_scene_rect;

namespace umbriel {

  class AnimationClock;
  class EffectRegistry;
  class View;
  struct ViewServices;

  // How focus shows: the border colors and the shade that darkens unfocused content.
  class FocusChrome {
  public:
    FocusChrome(View& view, const ViewServices& services);

    FocusChrome(const FocusChrome&) = delete;
    FocusChrome& operator=(const FocusChrome&) = delete;

    // Focus ring only. The focus manager drives it.
    // While the workspace defers focus chrome, a layout member records `focused` instead of drawing it.
    void setFocused(bool focused);
    // Draw the focus a deferred setFocused recorded, if any.
    void applyDeferredFocus();
    // Jump focus appearance and unfocused dim to their targets. For views revealed after focus changed while
    // they were hidden, so the reveal does not replay the transition.
    void settle();
    // Head the unfocused shade for the current focus, fading it on a focus change and snapping it otherwise;
    // animation.dim_unfocused times it.
    void retargetShade(bool focusChanged);
    void syncShade();
    void retargetBorder(bool focusChanged);
    wlr_scene_rect* shade() const { return m_shade; }
    const AnimatedColor& innerColor() const { return m_innerColor; }
    const AnimatedColor& outerColor() const { return m_outerColor; }
    // Advances the shade and border colors. True while either fades.
    bool tick(double nowMsec);
    bool animating() const { return m_dim.animating() || m_innerColor.animating() || m_outerColor.animating(); }
    void windowUnmapped();
    const AnimatedValue& dim() const { return m_dim; }
    bool focused() const { return m_focused; }

  private:
    View& m_view;
    AnimationClock& m_clock;
    EffectRegistry& m_effectRegistry;

    // Darkens the client content while unfocused: directly above the root surface tree in the content tree, so it
    // travels with content effects while popups, borders, and the title bar stay above it.
    wlr_scene_rect* m_shade = nullptr;
    AnimatedColor m_innerColor;
    AnimatedColor m_outerColor;
    // The brightness m_shade leaves: 1 when focused, 1 - animation.dim_unfocused.dim when unfocused.
    AnimatedValue m_dim{1.0};
    bool m_focused = false;
    std::optional<bool> m_deferredFocus;
  };

} // namespace umbriel
