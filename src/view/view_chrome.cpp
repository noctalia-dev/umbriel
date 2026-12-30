#include "config/config.h"
#include "core/log.h"
#include "core/tracy.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/background_effect.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/surface_blur.h"
#include "server/server.h"
#include "view/view.h"

#include <algorithm>
#include <array>
extern "C" {
#include <umbrielfx/render/effect.h>
}
#include "scene/presentation_coords.h"
#include "scene/ssd_frame.h"
#include "scene/tab_label_cache.h"
#include "view/size_hints.h"
#include "view/view_internal.h"
// clang-format off
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace umbriel {
  namespace {
    constexpr Logger kLog("view");

    // An explicit request is always honored. A client without a preference draws its own controls when title bars are
    // off, so it is never left without any (rule/decoration_no_preference).
    wlr_xdg_toplevel_decoration_v1_mode
    resolvedDecorationMode(const wlr_xdg_toplevel_decoration_v1& decoration, TitleBarMode mode) {
      if (decoration.requested_mode != WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_NONE) {
        return decoration.requested_mode;
      }
      return mode == TitleBarMode::Off ? WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
                                       : WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
    }
  } // namespace

  int View::titleBarHeight() const {
    if (!wantsTitleBar(m_titleBarMode.value_or(config().appearance.titleBar.mode))
        || scheduledFullscreen()
        || (m_tiled && m_workspace != nullptr && m_workspace->inTabGroup(this))) {
      return 0;
    }
    return m_titleBarStyle.height;
  }

  ChromeFrame View::chromeFrame() const {
    if (const int height = titleBarHeight(); height > 0) {
      return {.extension = {.top = height}, .insideBorder = true};
    }
    if (m_chromeAttachment == nullptr || m_maximizedToEdges || scheduledFullscreen() || currentFullscreen()) {
      return {};
    }
    return m_chromeAttachment->sharedFrame();
  }

  bool View::wantsTitleBar(TitleBarMode mode) const {
    if (mode == TitleBarMode::Off) {
      return false;
    }
    if (mode == TitleBarMode::Forced) {
      return true;
    }
    if (m_xsurface != nullptr) {
      return m_xsurface->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
    }
    return m_xdgDecorationPreference.value_or(m_legacyDecorationPreference.value_or(mode == TitleBarMode::On));
  }

  void View::refreshTitleBar() {
    if (!m_mapped) {
      return;
    }
    updateBorderGeometry();
    applyCornerRadius();
    updateBlur();
    updateShadow();
    refitFloatingMaximized();
  }

  void View::setXdgDecoration(wlr_xdg_toplevel_decoration_v1* decoration) {
    m_xdgDecoration = decoration;
    std::optional<bool> serverSide;
    if (decoration != nullptr) {
      serverSide = decoration->requested_mode != WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    }
    if (m_xdgDecorationPreference != serverSide) {
      m_xdgDecorationPreference = serverSide;
      refreshTitleBar();
    }
    // Every request gets an answer, even an unchanged one. Before the initial commit, the opening configure answers.
    if (decoration != nullptr && decoration->toplevel->base->initialized) {
      wlr_xdg_toplevel_decoration_v1_set_mode(
          decoration, resolvedDecorationMode(*decoration, m_titleBarMode.value_or(config().appearance.titleBar.mode))
      );
    }
  }

  void View::syncXdgDecorationMode(TitleBarMode mode) {
    if (m_xdgDecoration == nullptr || !m_xdgDecoration->toplevel->base->initialized) {
      return;
    }
    const auto resolved = resolvedDecorationMode(*m_xdgDecoration, mode);
    if (resolved != m_xdgDecoration->scheduled_mode) {
      wlr_xdg_toplevel_decoration_v1_set_mode(m_xdgDecoration, resolved);
    }
  }

  void View::setLegacyDecorationPreference(std::optional<bool> serverSide) {
    if (m_legacyDecorationPreference == serverSide) {
      return;
    }
    m_legacyDecorationPreference = serverSide;
    refreshTitleBar();
  }

  void View::onSetDecorations(wl_listener* listener, void*) {
    View* self = wl_container_of(listener, self, m_setDecorations);
    self->handleSetDecorations();
  }

  void View::handleSetDecorations() { refreshTitleBar(); }

  SsdFramePoint View::ssdFramePointAt(double lx, double ly) const {
    if (m_ssdFrame == nullptr) {
      return {};
    }
    double x = 0;
    double y = 0;
    if (!sceneNodePresentationCoords(&m_contentTree->node, &x, &y)) {
      return {};
    }
    return m_ssdFrame->pointAt(lx - x, ly - y);
  }

  void View::syncSsdFrame() {
    if (!m_mapped) {
      return;
    }
    const int previousHeight = m_ssdFrame != nullptr ? m_ssdFrame->titleBarHeight() : 0;
    if (previousHeight != titleBarHeight()) {
      placementFactsChanged();
      m_server->stateEvents().changed(StateEvent::Windows);
    }
    if ((titleBarHeight() > 0 || !m_tiled) && m_ssdFrame == nullptr) {
      m_ssdFrame =
          std::make_unique<SsdFrame>(m_server->effects(), chromeParent(), TabLabelCache::shared(), m_sceneTree);
      // The backdrop node outlives the frame across remaps and mode changes; the new title fill belongs above it.
      if (wlr_scene_blur* backdrop = m_decoration.blurNode(); backdrop != nullptr) {
        wlr_scene_node_lower_to_bottom(&backdrop->node);
      }
    }
    if (m_ssdFrame == nullptr) {
      return;
    }
    const SizeHints hints = sizeHints();
    const bool fixed = hints.maxWidth > 0
        && hints.maxWidth == hints.minWidth
        && hints.maxHeight > 0
        && hints.maxHeight == hints.minHeight;
    m_ssdFrame->setTitle(title() != nullptr ? title() : "");
    m_ssdFrame->setResizable(!m_tiled && !attachedUtility());
    m_ssdFrame->setMaximizeEnabled(!fixed);
    syncTitleBarButtons();
    m_ssdFrame->setMaximized(scheduledMaximized() || floatingMaximized());
    m_ssdFrame->setFocused(m_borderFocusedState);
    m_ssdFrame->setAlphas(chromeAlpha(), blurAlpha());
    m_ssdFrame->setStyle(m_titleBarStyle);
    m_ssdFrame->setColors(m_titleBarColors);
    applyBorderColors();
    m_ssdFrame->setBlurOptions(blurOptions());
    m_ssdFrame->setBlurLive(m_dragBlurLive);
    const wlr_box content =
        m_presentedBox.width > 0 && m_presentedBox.height > 0 ? m_presentedBox : committedContentBox();
    layoutChromeAttachment(content.width, content.height);
    wlr_scene_node_raise_to_top(&m_attachmentTree->node);
  }

  void View::syncTitleBarButtons() {
    if (m_ssdFrame == nullptr) {
      return;
    }
    const std::vector<TitleBarButton>& configured =
        m_titleBarButtons ? *m_titleBarButtons : config().appearance.titleBar.buttons;
    const bool canMinimize = minimizable();
    std::array<TitleBarButton, kTitleBarButtonCount> shown{};
    size_t count = 0;
    for (const TitleBarButton button : configured) {
      if ((button != TitleBarButton::Minimize || canMinimize) && count < shown.size()) {
        shown[count++] = button;
      }
    }
    m_ssdFrame->setButtons(std::span(shown.data(), count));
  }

  void View::syncTitleBarStyle() {
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setStyle(m_titleBarStyle);
    }
  }

  void View::syncTitleBarColors() {
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setColors(m_titleBarColors);
    }
  }

  bool View::decorated() const { return m_decoration.bordersVisible(); }

  int View::borderInset() const { return decorated() ? m_decoration.totalBorderWidth() : 0; }

  int View::surfaceRadius() const {
    return decorated() && !scheduledFullscreen() ? nestedRadius(m_decoration.cornerRadius(), borderInset()) : 0;
  }

  int View::tuckedSurfaceRadius() const {
    // Tuck the arc slightly under an opaque border so their antialiased edges overlap instead of letting the backdrop
    // bleed through the seam.
    const int radius = surfaceRadius();
    return radius > 0 ? std::max(1, radius - std::min(opaqueBorderInset(), 2)) : 0;
  }

  int View::opaqueBorderInset() const {
    if (!decorated() || scheduledFullscreen()) {
      return 0;
    }
    const auto& inner = m_borderColorAnim.current();
    const auto& outer = m_outerBorderColorAnim.current();
    const float opacity = effectiveOpacity();
    // Above 0.8 alpha, tucking the surface under the border produces less error than the two-layer AA seam; require
    // 0.85 so near-opaque window rules (e.g. opacity = 0.95) stay seam-free without showing behind translucent borders.
    constexpr float kOverlapAlpha = 0.85F;
    if (m_decoration.borderWidth() > 0 && inner[3] * opacity < kOverlapAlpha) {
      return 0;
    }
    int inset = m_decoration.borderWidth();
    if (outer[3] * opacity >= kOverlapAlpha) {
      inset += m_decoration.outerBorderWidth();
    }
    return inset;
  }

  void View::setBorderFocused(bool focused) {
    if (m_workspace != nullptr && m_workspace->defersFocusChrome(this)) {
      m_deferredBorderFocus = focused;
      return;
    }
    m_deferredBorderFocus.reset();
    const bool focusChanged = m_borderFocusedState != focused;
    m_borderFocusedState = focused;
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->setFocused(focused);
    }
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setFocused(focused);
    }

    retargetFocusShade(focusChanged);

    if (focusChanged && m_mapped) {
      applyDynamicRules();
    } else {
      updateBorderColor(focusChanged);
    }
  }

  void View::retargetFocusShade(bool focusChanged) {
    const auto& animation = config().animation;
    const auto& dim = dimUnfocusedAnimation();
    const double target = m_borderFocusedState || !m_mapped ? 1.0 : 1.0 - dim.dim;
    const bool fades = m_mapped && animation.enabled && dim.enabled;
    // A running fade lands at once when a reload turns fading off.
    if (!focusChanged && target == m_focusDim.target() && (fades || !m_focusDim.animating())) {
      return;
    }
    // A preset on the event plays on every focus change, even one that leaves the shade where it is. A rule's own
    // selection counts too, so `dim = 0` with a rule-selected shader still runs.
    const std::string* dimEffect = animationEffectOverride(AnimationEvent::DimUnfocused);
    const bool resolvedPreset = m_server->effects().animationEffect(AnimationEvent::DimUnfocused, dimEffect) != nullptr;
    const bool moves = target != m_focusDim.current() || resolvedPreset;
    if (focusChanged && fades && moves) {
      m_focusDim.retarget(target, dim.durationMs, dim.curve);
      if (const DesktopOutput* out = currentOutput()) {
        m_focusDim.seedStartMsec(out->latestVblankMsec(m_server->animations()));
      }
      scheduleFrame();
    } else {
      m_focusDim.snap(target);
    }
    syncFocusShade();
  }

  void View::syncFocusShade() {
    if (m_sceneTree == nullptr || m_contentTree == nullptr) {
      return;
    }
    // Overshooting curves can push the brightness past [0, 1]. The shade fades with the window it covers. A fully
    // opaque shade would cull the surface below it, and a window that stays presented gets no frame callbacks from
    // anywhere else, so the shade stops one step short of opaque, which still draws black.
    static constexpr float kDarkest = 1.0F - 0x1p-24F;
    const float alpha =
        std::min(static_cast<float>(std::clamp(1.0 - m_focusDim.current(), 0.0, 1.0)) * effectiveOpacity(), kDarkest);
    // The content tree outlives an unmap, and only the shade's place directly above the surface keeps popups, borders,
    // and title-bar chrome undimmed above it.
    wlr_scene_node* surface =
        m_mapped && alpha > 0.0F ? view_detail::toplevelSurfaceTreeNode(m_contentTree, rootSurface()) : nullptr;
    if (surface == nullptr) {
      if (m_focusShade != nullptr) {
        wlr_scene_node_set_enabled(&m_focusShade->node, false);
      }
      return;
    }
    if (m_focusShade == nullptr) {
      static constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
      m_focusShade = wlr_scene_rect_create(m_contentTree, 0, 0, kClear.data());
      if (m_focusShade == nullptr) {
        return;
      }
      // Hidden until it is placed and sized, so creation damages nothing. Presses reach the client below it.
      wlr_scene_node_set_enabled(&m_focusShade->node, false);
      m_focusShade->accepts_input = false;
    }
    wlr_scene_node_place_above(&m_focusShade->node, surface);
    const ClientSize size = chromeContentSize();
    const int radius = surfaceRadius();
    const std::array<float, 4> color{0.0F, 0.0F, 0.0F, alpha};
    wlr_scene_rect_set_color(m_focusShade, color.data());
    wlr_scene_rect_set_size(m_focusShade, std::max(size.width, 0), std::max(size.height, 0));
    // Content meets the chrome along a square seam.
    wlr_scene_rect_set_corner_radii(m_focusShade, seamCorners(radius, chromeFrame().extension));
    wlr_scene_node_set_enabled(&m_focusShade->node, true);
  }

  void View::applyDeferredBorderFocus() {
    if (const std::optional<bool> focused = std::exchange(m_deferredBorderFocus, std::nullopt)) {
      setBorderFocused(*focused);
    }
  }

  void View::updateBorderColor(bool focusChanged) {
    const auto& animation = config().animation;
    const Config::Colors::Border& colors = m_decoration.borderColors();
    const auto& targetBase = m_borderFocusedState ? colors.focused : colors.unfocused;
    const auto& border = borderAnimation();
    const bool borderAnimates = m_mapped && animation.enabled && border.enabled && borderInset() > 0;
    const auto update = [&](AnimatedColor& value, const auto& target, bool focusEvent) {
      if (borderAnimates && (focusChanged || value.animating())) {
        if (value.target() != target || (focusChanged && focusEvent)) {
          value.retarget(target, border.durationMs, border.curve);
          scheduleFrame();
        }
      } else {
        value.snap(target);
      }
    };
    update(m_borderColorAnim, targetBase, true);
    update(m_outerBorderColorAnim, colors.outer, false);
    applyBorderColors();
  }

  void View::applyBorderColors() {
    const auto& inner = m_borderColorAnim.current();
    const auto& outer = m_outerBorderColorAnim.current();
    const float opacity = effectiveOpacity();
    m_decoration.setBorderRawColors(inner, outer, opacity);
    const int inset = opaqueBorderInset();
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setOpaqueBorderInset(inset);
    }
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->setOpaqueBorderInset(inset);
    }
    if (m_surfaceOpaqueBorderInset != inset) {
      m_surfaceOpaqueBorderInset = inset;
      if (m_contentTree != nullptr) {
        applyCornerRadius();
      }
    }
  }

  void View::settleFocusChrome() {
    if (!m_borderColorAnim.animating()
        && !m_outerBorderColorAnim.animating()
        && !m_focusDim.animating()
        && !m_ruleOpacity.animating()
        && !m_ruleBlur.animating()) {
      return;
    }
    m_borderColorAnim.snap(m_borderColorAnim.target());
    m_outerBorderColorAnim.snap(m_outerBorderColorAnim.target());
    m_focusDim.snap(m_focusDim.target());
    m_ruleOpacity.snap(m_ruleOpacity.target());
    m_ruleBlur.snap(m_ruleBlur.target());
    setFadeAlpha(m_fadeAlpha);
    updateBlur();
    syncAnimationEffects();
  }

  void View::setUrgent(bool urgent) {
    if (m_urgent == urgent) {
      return;
    }
    m_urgent = urgent;
    if (m_workspace != nullptr) {
      m_workspace->updateUrgent();
      // A hidden tab can only ask for attention through its slot in the bar.
      m_workspace->tabs().memberChanged(this);
    }
    m_server->stateEvents().changed(StateEvent::Windows);
  }

  View::ClientSize View::chromeContentSize() const {
    if (m_mapped && m_presentation.width() > 0 && m_presentation.height() > 0) {
      return {.width = m_presentation.width(), .height = m_presentation.height()};
    }
    const wlr_box content = committedContentBox();
    return {.width = content.width, .height = content.height};
  }

  void View::applyCornerRadius() {
    // Every buffer under the toplevel's surface tree is rounded against the complete frame, so the arc
    // lands on the window's corners whichever surface (main or subsurface) draws them. Popups are excluded: their
    // surface is its own root.
    const int radius = tuckedSurfaceRadius();
    // Layout targets, resize animations, and pending floating restores can lead committed geometry. Round the
    // presented frame while the client redraws.
    const ClientSize size = chromeContentSize();
    const ChromeFrame frame = chromeFrame();
    struct Ctx {
      View* view;
      int radius;
      fx_corner_radii corners;
      int contentWidth;
      int contentHeight;
      FrameExtension extension;
      int treeX;
      int treeY;
    } ctx{
        this,
        radius,
        borderCorners(radius, frame),
        size.width,
        size.height,
        frame.borderExtension(),
        m_contentTree->node.x,
        m_contentTree->node.y,
    };
    wlr_scene_node_for_each_buffer(
        &m_contentTree->node,
        [](wlr_scene_buffer* buffer, int sx, int sy, void* data) {
          auto* ctx = static_cast<Ctx*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface == nullptr
              || wlr_surface_get_root_surface(sceneSurface->surface) != ctx->view->rootSurface()) {
            return;
          }

          // The iterator accumulates positions from the node it was handed, so subtracting the tree's own position
          // yields tree-local coordinates. The xdg scene helper places the surface tree at (-geometry.x, -geometry.y),
          // which puts the content box at the tree origin, and the corner box is node-relative.
          const wlr_box cornerBox{
              ctx->treeX - sx - ctx->extension.left,
              ctx->treeY - sy - ctx->extension.top,
              ctx->contentWidth + ctx->extension.left + ctx->extension.right,
              ctx->contentHeight + ctx->extension.top + ctx->extension.bottom,
          };
          // Always set, zeros included: a window that lost its radius must lose the box with it.
          wlr_scene_buffer_set_corner_radii(buffer, ctx->corners);
          wlr_scene_buffer_set_corner_box(buffer, ctx->radius > 0 ? &cornerBox : nullptr);
        },
        &ctx
    );
    syncFocusShade();
  }

  void View::updateDimBehind() {
    if (m_sceneTree == nullptr) {
      return;
    }
    DesktopOutput* out = currentOutput();
    const bool overview = m_server->overview() != nullptr && m_server->overview()->active();
    const float alpha = m_mapped && out != nullptr && !overview
        ? static_cast<float>(resolvedRules().dimBehind.value_or(0.0)) * m_fadeAlpha
        : 0.0F;
    const wlr_box box = out != nullptr ? out->layoutBox() : wlr_box{};
    if (!wlr_scene_node_set_dim_behind(&m_sceneTree->node, &box, std::clamp(alpha, 0.0F, 1.0F))) {
      kLog.error("failed to allocate window dim backdrop");
    }
  }

  void View::updateBlur() {
    const ClientSize size = chromeContentSize();
    updateBlur(size.width, size.height);
  }

  SurfaceBlurOptions View::blurOptions() const {
    auto options = m_decoration.blurOptions();
    // A disabled target must keep drawing until its focus transition reaches zero.
    options.enabled = m_ruleBlur.current() > 0.0 || m_ruleBlur.target() > 0.0;
    const auto* backdrop = m_server->effects().preset(options.backdropEffect, EffectKind::Backdrop);
    const auto* preset = m_server->effects().presetConfig(options.backdropEffect);
    const bool sharedGlass = preset != nullptr && preset->backdropInput.includeTitleBar && backdrop != nullptr;
    const auto& blur = config().appearance.blur;
    const bool clientRequested = options.clientRequests.value_or(blur.clientRequests)
        && rootSurface() != nullptr
        && m_server->backgroundEffect() != nullptr
        && m_server->backgroundEffect()->region(rootSurface()) != nullptr;
    // Keep client requests on their existing path: they can give the client a
    // different region and fade from the title bar. Cached blur remains separate.
    const bool sharedNative = blur.includeTitleBar
        && blur.enabled
        && options.enabled.value_or(false)
        && !options.optimized.value_or(blur.optimized)
        && backdrop == nullptr
        && !clientRequested;
    const float titleAlpha =
        (m_borderFocusedState ? m_titleBarColors.background : m_titleBarColors.backgroundUnfocused)[3];
    if ((sharedGlass || sharedNative) && titleAlpha * chromeAlpha() < 1.0F && titleAlpha >= options.ignoreAlpha) {
      options.frameTop = titleBarHeight();
      options.frameSeparator = sharedGlass;
    }
    return options;
  }

  float View::blurAlpha() const {
    const bool backdrop = !m_effects.backdropName().empty()
        && m_server->effects().preset(m_effects.backdropName(), EffectKind::Backdrop) != nullptr;
    return m_fadeAlpha
        * m_overviewOpacity
        * (backdrop ? 1.0F : static_cast<float>(std::clamp(m_ruleBlur.current(), 0.0, 1.0)));
  }

  float View::surfaceBlurAlpha() const {
    // A client request is its own opt-in, so the rule's blur fade must not gate it; a window with a rule keeps the
    // rule's fade. Both paths still follow the lifecycle fade and the overview dim.
    const auto& blur = config().appearance.blur;
    const bool clientBlur = m_clientBlurRequested
        && blur.enabled
        && m_decoration.blurOptions().clientRequests.value_or(blur.clientRequests);
    return clientBlur ? m_fadeAlpha * m_overviewOpacity : blurAlpha();
  }

  void View::syncClientBlur(wlr_surface* surface) {
    if (surface == nullptr || surface != rootSurface() || m_server->backgroundEffect() == nullptr) {
      return;
    }
    const pixman_region32_t* committed = m_server->backgroundEffect()->region(surface);
    const bool requested = committed != nullptr;
    const bool changed =
        requested != m_clientBlurRequested || (requested && !pixman_region32_equal(committed, &m_clientBlurRegion));
    if (!changed) {
      return;
    }
    pixman_region32_clear(&m_clientBlurRegion);
    if (committed != nullptr) {
      pixman_region32_copy(&m_clientBlurRegion, committed);
    }
    m_clientBlurRequested = requested;
    updateBlur();
  }

  void View::updateBlur(int contentWidth, int contentHeight) {
    UMBRIEL_ZONE("View::updateBlur");
    const auto options = blurOptions();
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setBlurOptions(options);
      m_ssdFrame->setAlphas(chromeAlpha(), blurAlpha());
    }
    if (currentFullscreen() && fullscreenOpaque()) {
      m_decoration.hideBlur();
      return;
    }
    const wlr_box nodeBox{0, 0, contentWidth, contentHeight};
    // A shared title-bar backdrop rounds the whole frame; other attached chrome
    // retains the content's square seam on its own edge.
    const fx_corner_radii corners = options.frameTop > 0 ? corner_radii_all(tuckedSurfaceRadius())
                                                         : seamCorners(surfaceRadius(), chromeFrame().extension);
    // A client request (ext_background_effect_v1) opts the surface in and clips the blur to its region.
    const pixman_region32_t* clientRegion =
        m_server->backgroundEffect() != nullptr ? m_server->backgroundEffect()->region(rootSurface()) : nullptr;
    m_clientBlurRequested = clientRegion != nullptr;
    const wlr_box geometry = geometryBox();
    // An owned or grabbed presentation stretches the committed geometry over the node; otherwise the buffer is drawn
    // 1:1 from its own origin, which a fullscreen offset shifts and a tile crop keeps.
    const bool stretched = layoutPresentationOwned() || sizeGrabActive();
    const ClientBlurRegion clientBlur{
        .region = clientRegion,
        .source = stretched ? geometry
                            : wlr_box{
                                  geometry.x - m_presentation.offsetX(),
                                  geometry.y - m_presentation.offsetY(),
                                  contentWidth,
                                  contentHeight,
                              },
    };
    m_decoration.updateBlur(
        m_contentTree, rootSurface(),
        {.node = nodeBox,
         .surface = geometry,
         .corners = corners,
         .surfaceOpacity = surfaceOpacity(),
         .client = clientBlur},
        surfaceBlurAlpha(), options
    );
  }

  void View::updateShadow() {
    // An unmap commit can carry a non-zero xdg window geometry; never re-enable the shadow while unmapped
    // (pinned by render/unmap_shadow_linger).
    if (!m_mapped || scheduledFullscreen() || m_maximizedToEdges) {
      m_decoration.hideShadow();
      return;
    }
    // Shadows follow the presented frame through layout changes, animations, and pending floating restores.
    const ClientSize size = chromeContentSize();
    updateShadow(size.width, size.height);
  }

  void View::updateShadow(int contentWidth, int contentHeight) {
    UMBRIEL_ZONE("View::updateShadow");
    const int borderTotal = borderInset();
    m_decoration.updateShadow(
        contentWidth, contentHeight, borderTotal, decorated() ? m_decoration.cornerRadius() : 0, chromeFrame().extension
    );
    m_decoration.setShadowAnimationSource(&m_contentTree->node);
  }

  void View::showDecorations(bool enabled) {
    m_decoration.ensureBorders(m_contentTree);
    m_decoration.setBordersEnabled(enabled);
    updateBorderGeometry();
    applyCornerRadius();
    updateBlur();
    updateShadow();
  }

  void View::updateBorderGeometry() {
    const ClientSize size = chromeContentSize();
    updateBorderGeometry(size.width, size.height);
  }

  void View::updateBorderGeometry(int contentWidth, int contentHeight) {
    syncSsdFrame();
    m_decoration.updateBorderGeometry(contentWidth, contentHeight, chromeFrame());
    layoutChromeAttachment(contentWidth, contentHeight);
  }

  void View::setChromeAttachment(std::unique_ptr<ViewChromeAttachment> attachment) {
    m_chromeAttachment = std::move(attachment);
    if (m_chromeAttachment == nullptr) {
      return;
    }
    m_chromeAttachment->setFocused(m_borderFocusedState);
    m_chromeAttachment->setAlpha(chromeAlpha());
    m_chromeAttachment->setOpaqueBorderInset(opaqueBorderInset());
    if (m_chromeContentWidth <= 0 || m_chromeContentHeight <= 0) {
      const wlr_box content = committedContentBox();
      layoutChromeAttachment(content.width, content.height);
    } else {
      layoutChromeAttachment(m_chromeContentWidth, m_chromeContentHeight);
    }
    // Chrome joins the frame after the attachment tree, which must stay on top.
    wlr_scene_node_raise_to_top(&m_attachmentTree->node);
  }

  void View::layoutChromeAttachment(int contentWidth, int contentHeight) {
    m_chromeContentWidth = contentWidth;
    m_chromeContentHeight = contentHeight;
    if (m_contentTree == nullptr) {
      return;
    }
    const DesktopOutput* output = currentOutput();
    ViewChromeGeometry geometry{
        .contentX = 0,
        .contentY = 0,
        .contentWidth = contentWidth,
        .contentHeight = contentHeight,
        .borderInset = borderInset(),
        .cornerRadius = m_maximizedToEdges ? 0 : decorationCornerRadius(),
        .titleBarHeight = titleBarHeight(),
        .scale = output != nullptr ? output->wlr()->scale : 1.0F,
        .suppressed = !m_mapped || scheduledFullscreen() || currentFullscreen(),
    };
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->layout(geometry);
    }
    geometry.suppressed = geometry.suppressed || m_maximizedToEdges;
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->layout(geometry);
    }
  }

  void View::refreshConfigChrome() {
    syncSsdFrame();
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->reloadConfig();
    }
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->reloadConfig();
    }
    // Temporary unfocus would consume pool selections during an unrelated reload.
    setBorderFocused(m_borderFocusedState);
    updateBorderGeometry();
    applyCornerRadius();
    applyDynamicRules();
    if (notifyAloneStateChanged()) {
      placementFactsChanged();
    }
    updateShadow();
    reloadBackdropColor();
    syncModalShade();
  }
} // namespace umbriel
