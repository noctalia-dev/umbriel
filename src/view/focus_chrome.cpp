#include "view/focus_chrome.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/ssd_frame.h"
#include "view/animation_rules.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>

namespace umbriel {

  FocusChrome::FocusChrome(View& view, const ViewServices& services)
      : m_view(view), m_clock(services.scene.clock), m_effectRegistry(services.scene.effects) {}

  void FocusChrome::setFocused(bool focused) {
    if (m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->reflow().defersFocusChrome(&m_view)) {
      m_deferredFocus = focused;
      return;
    }
    m_deferredFocus.reset();
    const bool focusChanged = m_focused != focused;
    m_focused = focused;
    if (m_view.chrome().attachment() != nullptr) {
      m_view.chrome().attachment()->setFocused(focused);
    }
    if (m_view.chrome().ssdFrame() != nullptr) {
      m_view.chrome().ssdFrame()->setFocused(focused);
    }

    retargetShade(focusChanged);

    if (focusChanged && m_view.mapped()) {
      m_view.ruleEffects().apply();
    } else {
      retargetBorder(focusChanged);
    }
  }

  void FocusChrome::retargetShade(bool focusChanged) {
    const auto& animation = config().animation;
    const auto& dim = ruledDimUnfocused(m_view.rules().resolved());
    const double target = m_focused || !m_view.mapped() ? 1.0 : 1.0 - dim.dim;
    const bool fades = m_view.mapped() && animation.enabled && dim.enabled;
    // A running fade lands at once when a reload turns fading off.
    if (!focusChanged && target == m_dim.target() && (fades || !m_dim.animating())) {
      return;
    }
    // A preset on the event plays on every focus change, even one that leaves the shade where it is. A rule's own
    // selection counts too, so `dim = 0` with a rule-selected shader still runs.
    const std::string* dimEffect = ruledEffect(m_view.rules().resolved(), AnimationEvent::DimUnfocused);
    const bool resolvedPreset = m_effectRegistry.animationEffect(AnimationEvent::DimUnfocused, dimEffect) != nullptr;
    const bool moves = target != m_dim.current() || resolvedPreset;
    if (focusChanged && fades && moves) {
      m_dim.retarget(target, dim.durationMs, dim.curve);
      if (const DesktopOutput* out = m_view.currentOutput()) {
        m_dim.seedStartMsec(out->latestVblankMsec(m_clock));
      }
      m_view.scheduleFrame();
    } else {
      m_dim.snap(target);
    }
    syncShade();
  }

  void FocusChrome::syncShade() {
    // Overshooting curves can push the brightness past [0, 1]. The shade fades with the window it covers. A fully
    // opaque shade would cull the surface below it, and a window that stays presented gets no frame callbacks from
    // anywhere else, so the shade stops one step short of opaque, which still draws black.
    static constexpr float kDarkest = 1.0F - 0x1p-24F;
    const float alpha = std::min(
        static_cast<float>(std::clamp(1.0 - m_dim.current(), 0.0, 1.0)) * m_view.opacity().effective(), kDarkest
    );
    // The content tree outlives an unmap, and only the shade's place directly above the surface keeps popups, borders,
    // and title-bar chrome undimmed above it.
    wlr_scene_node* surface = m_view.mapped() && alpha > 0.0F ? m_view.surfaceNode() : nullptr;
    if (surface == nullptr) {
      if (m_shade != nullptr) {
        wlr_scene_node_set_enabled(&m_shade->node, false);
      }
      return;
    }
    if (m_shade == nullptr) {
      static constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
      m_shade = wlr_scene_rect_create(m_view.contentTree(), 0, 0, kClear.data());
      if (m_shade == nullptr) {
        return;
      }
      // Hidden until it is placed and sized, so creation damages nothing. Presses reach the client below it.
      wlr_scene_node_set_enabled(&m_shade->node, false);
      m_shade->accepts_input = false;
    }
    wlr_scene_node_place_above(&m_shade->node, surface);
    const SurfaceSize size = m_view.chrome().contentSize();
    const int radius = m_view.chrome().surfaceRadius();
    const std::array<float, 4> color{0.0F, 0.0F, 0.0F, alpha};
    wlr_scene_rect_set_color(m_shade, color.data());
    wlr_scene_rect_set_size(m_shade, std::max(size.width, 0), std::max(size.height, 0));
    // Content meets the chrome along a square seam.
    wlr_scene_rect_set_corner_radii(m_shade, seamCorners(radius, m_view.chrome().frame().extension));
    wlr_scene_node_set_enabled(&m_shade->node, true);
  }

  void FocusChrome::applyDeferredFocus() {
    if (const std::optional<bool> focused = std::exchange(m_deferredFocus, std::nullopt)) {
      setFocused(*focused);
    }
  }

  void FocusChrome::retargetBorder(bool focusChanged) {
    const auto& animation = config().animation;
    const ColorsConfig::Border& colors = m_view.chrome().decoration().borderColors();
    const auto& targetBase = m_focused ? colors.focused : colors.unfocused;
    const auto& border = ruledBorder(m_view.rules().resolved());
    const bool borderAnimates =
        m_view.mapped() && animation.enabled && border.enabled && m_view.chrome().borderInset() > 0;
    const auto update = [&](AnimatedColor& value, const auto& target, bool focusEvent) {
      if (borderAnimates && (focusChanged || value.animating())) {
        if (value.target() != target || (focusChanged && focusEvent)) {
          value.retarget(target, border.durationMs, border.curve);
          m_view.scheduleFrame();
        }
      } else {
        value.snap(target);
      }
    };
    update(m_innerColor, targetBase, true);
    update(m_outerColor, colors.outer, false);
    m_view.chrome().applyBorderColors();
  }

  void FocusChrome::settle() {
    if (!m_innerColor.animating()
        && !m_outerColor.animating()
        && !m_dim.animating()
        && !m_view.opacity().fading()
        && !m_view.blur().fading()) {
      return;
    }
    m_innerColor.snap(m_innerColor.target());
    m_outerColor.snap(m_outerColor.target());
    m_dim.snap(m_dim.target());
    m_view.opacity().settle();
    m_view.blur().settle();
    m_view.opacity().reapply();
    m_view.blur().update();
    m_view.effectBindings().sync();
  }

  bool FocusChrome::tick(double nowMsec) {
    bool active = false;
    if (m_dim.tick(nowMsec)) {
      if (m_effectRegistry.animationPreset(
              AnimationEvent::DimUnfocused, ruledEffect(m_view.rules().resolved(), AnimationEvent::DimUnfocused)
          )
          == nullptr) {
        m_dim.finishQuantizedSpringTail(AnimatedValue::kAlphaQuantizationSteps);
      }
      syncShade();
      active = m_dim.animating();
    }
    const bool innerChanged = m_innerColor.tick(nowMsec);
    const bool outerChanged = m_outerColor.tick(nowMsec);
    if (innerChanged || outerChanged) {
      m_view.chrome().applyBorderColors();
      active = active || m_innerColor.animating() || m_outerColor.animating();
    }
    return active;
  }

  void FocusChrome::windowUnmapped() {
    // The close snapshot already carries the shade. Unfocusing on the way out may have started a fade.
    m_dim.snap(1.0);
    m_outerColor.snap(m_outerColor.target());
    syncShade();
  }

} // namespace umbriel
