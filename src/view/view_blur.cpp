#include "view/view_blur.h"

#include "config/config.h"
#include "core/tracy.h"
#include "scene/background_effect.h"
#include "scene/effect_registry.h"
#include "scene/ssd_frame.h"
#include "view/animation_rules.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>

namespace umbriel {

  ViewBlur::ViewBlur(View& view, const ViewServices& services)
      : m_view(view), m_effectRegistry(services.scene.effects), m_backgroundEffects(services.backgroundEffects) {
    pixman_region32_init(&m_clientRegion);
  }

  ViewBlur::~ViewBlur() { pixman_region32_fini(&m_clientRegion); }

  void ViewBlur::followRule(const ResolvedWindowRule& rule, const RuleFade& fade) {
    if (fade.steer(m_ruleBlur, rule.blur.value_or(false) ? 1.0 : 0.0)) {
      m_view.scheduleFrame();
    }
  }

  void ViewBlur::update() {
    const SurfaceSize size = m_view.chrome().contentSize();
    update(size.width, size.height);
  }

  SurfaceBlurOptions ViewBlur::options() const {
    SurfaceBlurOptions options = m_view.chrome().decoration().blurOptions();
    // A disabled target must keep drawing until its focus transition reaches zero.
    options.enabled = m_ruleBlur.current() > 0.0 || m_ruleBlur.target() > 0.0;
    const auto* backdrop = m_effectRegistry.preset(options.backdropEffect, EffectKind::Backdrop);
    const auto* preset = m_effectRegistry.presetConfig(options.backdropEffect);
    const bool sharedGlass = preset != nullptr && preset->backdropInput.includeTitleBar && backdrop != nullptr;
    const auto& blur = config().appearance.blur;
    const bool clientRequested = options.clientRequests.value_or(blur.clientRequests)
        && m_view.role().surface() != nullptr
        && m_backgroundEffects.region(m_view.role().surface()) != nullptr;
    // Keep client requests on their existing path: they can give the client a
    // different region and fade from the title bar. Cached blur remains separate.
    const bool sharedNative = blur.includeTitleBar
        && blur.enabled
        && options.enabled.value_or(false)
        && !options.optimized.value_or(blur.optimized)
        && backdrop == nullptr
        && !clientRequested;
    const float titleAlpha =
        (m_view.focusChrome().focused() ? m_view.chrome().titleBarColors().background
                                        : m_view.chrome().titleBarColors().backgroundUnfocused)[3];
    if ((sharedGlass || sharedNative)
        && titleAlpha * m_view.chrome().alpha() < 1.0F
        && titleAlpha >= options.ignoreAlpha) {
      options.frameTop = m_view.chrome().titleBarHeight();
      options.frameSeparator = sharedGlass;
    }
    return options;
  }

  float ViewBlur::alpha() const {
    const bool backdrop = !m_view.effectBindings().effects().backdropName().empty()
        && m_effectRegistry.preset(m_view.effectBindings().effects().backdropName(), EffectKind::Backdrop) != nullptr;
    return m_view.opacity().fadeAlpha()
        * m_view.opacity().overviewOpacity()
        * (backdrop ? 1.0F : static_cast<float>(std::clamp(m_ruleBlur.current(), 0.0, 1.0)));
  }

  float ViewBlur::surfaceAlpha() const {
    // A client request is its own opt-in, so the rule's blur fade must not gate it; a window with a rule keeps the
    // rule's fade. Both paths still follow the lifecycle fade and the overview dim.
    const auto& blur = config().appearance.blur;
    const bool clientBlur = m_clientRequested
        && blur.enabled
        && m_view.chrome().decoration().blurOptions().clientRequests.value_or(blur.clientRequests);
    return clientBlur ? m_view.opacity().fadeAlpha() * m_view.opacity().overviewOpacity() : alpha();
  }

  void ViewBlur::syncClient(wlr_surface* surface) {
    if (surface == nullptr || surface != m_view.role().surface()) {
      return;
    }
    const pixman_region32_t* committed = m_backgroundEffects.region(surface);
    const bool requested = committed != nullptr;
    const bool changed =
        requested != m_clientRequested || (requested && !pixman_region32_equal(committed, &m_clientRegion));
    if (!changed) {
      return;
    }
    pixman_region32_clear(&m_clientRegion);
    if (committed != nullptr) {
      pixman_region32_copy(&m_clientRegion, committed);
    }
    m_clientRequested = requested;
    update();
  }

  void ViewBlur::update(int contentWidth, int contentHeight) {
    UMBRIEL_ZONE("ViewBlur::update");
    const SurfaceBlurOptions blurOptions = options();
    if (m_view.chrome().ssdFrame() != nullptr) {
      m_view.chrome().ssdFrame()->setBlurOptions(blurOptions);
      m_view.chrome().ssdFrame()->setAlphas(m_view.chrome().alpha(), alpha());
    }
    if (m_view.role().currentFullscreen() && m_view.opacity().fullscreenOpaque()) {
      m_view.chrome().decoration().hideBlur();
      return;
    }
    const wlr_box nodeBox{0, 0, contentWidth, contentHeight};
    // A shared title-bar backdrop rounds the whole frame; other attached chrome
    // retains the content's square seam on its own edge.
    const fx_corner_radii corners = blurOptions.frameTop > 0
        ? corner_radii_all(m_view.chrome().tuckedSurfaceRadius())
        : seamCorners(m_view.chrome().surfaceRadius(), m_view.chrome().frame().extension);
    // A client request (ext_background_effect_v1) opts the surface in and clips the blur to its region.
    const pixman_region32_t* clientRegion = m_backgroundEffects.region(m_view.role().surface());
    m_clientRequested = clientRegion != nullptr;
    const wlr_box geometry = m_view.role().geometry();
    // An owned or grabbed presentation stretches the committed geometry over the node; otherwise the buffer is drawn
    // 1:1 from its own origin, which a fullscreen offset shifts and a tile crop keeps.
    const bool stretched = m_view.presentation().layoutPresentationOwned() || m_view.presentation().sizeGrabActive();
    const ClientBlurRegion clientBlur{
        .region = clientRegion,
        .source = stretched ? geometry
                            : wlr_box{
                                  geometry.x - m_view.presentation().size().offsetX(),
                                  geometry.y - m_view.presentation().size().offsetY(),
                                  contentWidth,
                                  contentHeight,
                              },
    };
    m_view.chrome().decoration().updateBlur(
        m_view.contentTree(), m_view.role().surface(),
        {.node = nodeBox,
         .surface = geometry,
         .corners = corners,
         .surfaceOpacity = m_view.opacity().surface(),
         .client = clientBlur},
        surfaceAlpha(), blurOptions
    );
  }

} // namespace umbriel
