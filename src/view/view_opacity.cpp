#include "view/view_opacity.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/log.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/ssd_frame.h"
#include "scene/surface_blur.h"
#include "scene/update_batch.h"
#include "view/animation_rules.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  ViewOpacity::ViewOpacity(View& view, const ViewServices& services)
      : m_view(view), m_clock(services.scene.clock), m_overview(services.desktop.overview) {}

  float ViewOpacity::effective() const {
    // Overshooting curves can push this past [0, 1]; wlr_scene_buffer_set_opacity asserts.
    const float ruleOpacity = m_view.role().scheduledFullscreen() && config().appearance.opaqueFullscreen
        ? 1.0F
        : static_cast<float>(m_rule.current());
    const float fade = m_view.fade().composited() ? 1.0F : m_fadeAlpha;
    return std::clamp(fade * ruleOpacity * m_view.drag().opacity() * m_overviewOpacity, 0.0F, 1.0F);
  }

  float ViewOpacity::surface() const { return effective() * m_view.role().opacity(); }

  bool ViewOpacity::fullscreenOpaque() const {
    wlr_surface* surface = m_view.role().surface();
    if (const pixman_region32_t* shape = m_view.role().shape(surface)) {
      const pixman_box32_t bounds{0, 0, surface->current.width, surface->current.height};
      if (pixman_region32_contains_rectangle(shape, &bounds) != PIXMAN_REGION_IN) {
        return false;
      }
    }
    if (config().appearance.opaqueFullscreen) {
      return true;
    }
    if (m_rule.current() < 1.0) {
      return false;
    }
    if (m_view.role().opacity() < 1.0F) {
      return false;
    }
    if (const wlr_alpha_modifier_surface_v1_state* clientAlpha = wlr_alpha_modifier_v1_get_surface_state(surface);
        clientAlpha != nullptr && clientAlpha->multiplier < 1.0) {
      return false;
    }
    const wlr_box geometry = m_view.role().geometry();
    return geometry.width <= 0 || geometry.height <= 0 || !surfaceTransparent(surface, geometry);
  }

  void ViewOpacity::setFadeAlpha(float alpha) {
    // Overshooting curves can push this out of range; wlr_scene_buffer_set_opacity asserts opacity is in [0, 1].
    m_fadeAlpha = std::clamp(alpha, 0.0F, 1.0F);
    const SceneUpdateBatch batch(m_view.sceneTree()->node);
    apply();
    const float opacity = effective();
    // A composited fade captures the backdrop with the window; otherwise only surfaces carry the fade.
    m_view.presentation().size().setBackdropAlpha(m_view.fade().composited() ? 1.0F : m_fadeAlpha);
    m_view.chrome().applyBorderColors();
    // The analytic fallback still follows the lifecycle fade. Shader-shaped
    // shadows get their opacity from captured pixels instead of this multiplier.
    const float shadowOpacity = m_view.fade().composited() ? opacity * m_fadeAlpha : opacity;
    m_view.chrome().decoration().setAlpha(shadowOpacity, m_view.blur().surfaceAlpha());
    if (m_view.chrome().attachment() != nullptr) {
      m_view.chrome().attachment()->setAlpha(m_view.chrome().alpha());
    }
    if (m_view.chrome().ssdFrame() != nullptr) {
      m_view.chrome().ssdFrame()->setAlphas(m_view.chrome().alpha(), m_view.blur().alpha());
    }
    m_view.focusChrome().syncShade();
  }

  void ViewOpacity::setOverviewOpacity(float opacity) {
    const float clamped = std::clamp(opacity, 0.0F, 1.0F);
    if (clamped == m_overviewOpacity) {
      return;
    }
    m_overviewOpacity = clamped;
    reapply();
  }

  void ViewOpacity::retarget(double target) {
    const auto& opacityAnimation = ruledWindowsOpacity(m_view.rules().resolved());
    const bool animate = m_view.mapped() && config().animation.enabled && opacityAnimation.enabled;
    const auto now = static_cast<double>(m_clock.nowMsec());
    if (animate && m_rule.target() != target) {
      m_rule.tick(now);
      m_rule.retarget(target, opacityAnimation.durationMs, opacityAnimation.curve);
      m_rule.tick(now);
      m_view.scheduleFrame();
    } else if (!animate || m_rule.target() != target) {
      m_rule.snap(target);
    }
    refresh();
  }

  void ViewOpacity::refresh() {
    reapply();
    m_view.presentation().syncFullscreenOpaque();
    m_view.blur().update();
    if (m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->syncViewPresentation(&m_view);
    }
  }

  void ViewOpacity::open(const ResolvedWindowRule& rule) {
    if (rule.opacity) {
      m_rule.snap(*rule.opacity);
      reapply();
    }
  }

  void ViewOpacity::followRule(const ResolvedWindowRule& rule, const RuleFade& fade) {
    if (fade.steer(m_rule, m_override.value_or(rule.opacity.value_or(1.0)))) {
      m_view.scheduleFrame();
    }
  }

  bool ViewOpacity::tick(double nowMsec) {
    if (!m_rule.tick(nowMsec)) {
      return false;
    }
    m_rule.finishQuantizedSpringTail(AnimatedValue::kAlphaQuantizationSteps);
    return true;
  }

  void ViewOpacity::windowUnmapped() {
    m_rule.snap(1.0);
    m_override.reset();
  }

  void ViewOpacity::setOverride(double opacity) {
    m_override = std::clamp(opacity, 0.0, 1.0);
    retarget(*m_override);
  }

  void ViewOpacity::modifyOverride(double delta) { setOverride(m_rule.target() + delta); }

  void ViewOpacity::clearOverride() {
    if (!m_override.has_value()) {
      return;
    }
    m_override.reset();
    retarget(m_view.rules().resolved().opacity.value_or(1.0));
  }

  void ViewOpacity::apply() {
    // When a held snapshot masks this view without an active resize crossfade, hide the live surface so
    // semi-transparent surfaces do not double-composite. When a crossfade is bound, its empty output clip hides it
    // while letting frozen history capture the unattenuated pre-resize frame.
    const float opacity =
        m_view.effectBindings().heldSnapshotMasked() && !m_view.effectBindings().crossfadeBound() ? 0.0F : surface();
    if (!wlr_scene_node_set_surface_opacity(&m_view.contentTree()->node, opacity)) {
      kLog.error("failed to store compositor surface opacity");
      wl_resource_post_no_memory(m_view.role().surface()->resource);
    }
  }

  void ViewOpacity::updateDimBehind() {
    DesktopOutput* out = m_view.currentOutput();
    const bool overview = m_overview.active();
    const float alpha = m_view.mapped() && out != nullptr && !overview
        ? static_cast<float>(m_view.rules().resolved().dimBehind.value_or(0.0)) * m_fadeAlpha
        : 0.0F;
    const wlr_box box = out != nullptr ? out->layoutBox() : wlr_box{};
    if (!wlr_scene_node_set_dim_behind(&m_view.sceneTree()->node, &box, std::clamp(alpha, 0.0F, 1.0F))) {
      kLog.error("failed to allocate window dim backdrop");
    }
  }

} // namespace umbriel
