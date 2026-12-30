#include "view/view_chrome.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/state_events.h"
#include "core/tracy.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/presentation_coords.h"
#include "scene/ssd_frame.h"
#include "scene/tab_label_cache.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_services.h"
#include "view/xwayland_role.h"
#include "wlr.h"
#include "workspace/workspace.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    wlr_xdg_toplevel_decoration_v1_mode
    resolvedDecorationMode(const wlr_xdg_toplevel_decoration_v1& decoration, TitleBarMode mode) {
      if (decoration.requested_mode != WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_NONE) {
        return decoration.requested_mode;
      }
      return mode == TitleBarMode::Off ? WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
                                       : WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
    }
  } // namespace

  ViewChrome::ViewChrome(View& view, const ViewServices& services)
      : m_view(view), m_effectRegistry(services.scene.effects), m_events(services.session.events),
        m_decoration(&services.scene.effects), m_titleBarStyle(config().appearance.titleBar),
        m_titleBarColors(config().colors.titleBar) {}

  int ViewChrome::titleBarHeight() const {
    if (!wantsTitleBar(m_titleBarMode.value_or(config().appearance.titleBar.mode))
        || m_view.role().scheduledFullscreen()
        || (m_view.placement().tiled()
            && m_view.ownWorkspace() != nullptr
            && m_view.ownWorkspace()->inTabGroup(&m_view))) {
      return 0;
    }
    return m_titleBarStyle.height;
  }

  ChromeFrame ViewChrome::frame() const {
    if (const int height = titleBarHeight(); height > 0) {
      return {.extension = {.top = height}, .insideBorder = true};
    }
    if (m_attachment == nullptr
        || m_view.maximize().toEdges()
        || m_view.role().scheduledFullscreen()
        || m_view.role().currentFullscreen()) {
      return {};
    }
    return m_attachment->sharedFrame();
  }

  bool ViewChrome::wantsTitleBar(TitleBarMode mode) const {
    if (mode == TitleBarMode::Off) {
      return false;
    }
    if (mode == TitleBarMode::Forced) {
      return true;
    }
    if (m_view.role().xwayland() != nullptr) {
      return m_view.role().xwayland()->xsurface()->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
    }
    return m_xdgPreference.value_or(m_legacyPreference.value_or(mode == TitleBarMode::On));
  }

  void ViewChrome::refreshTitleBar() {
    if (!m_view.mapped()) {
      return;
    }
    updateBorderGeometry();
    applyCornerRadius();
    m_view.blur().update();
    updateShadow();
    m_view.floatingGeometry().refitMaximized();
  }

  void ViewChrome::setXdgDecoration(wlr_xdg_toplevel_decoration_v1* decoration) {
    m_xdgDecoration = decoration;
    std::optional<bool> serverSide;
    if (decoration != nullptr) {
      serverSide = decoration->requested_mode != WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    }
    if (m_xdgPreference != serverSide) {
      m_xdgPreference = serverSide;
      refreshTitleBar();
    }
    // Every request gets an answer, even an unchanged one. Before the initial commit, the opening configure answers.
    if (decoration != nullptr && decoration->toplevel->base->initialized) {
      wlr_xdg_toplevel_decoration_v1_set_mode(
          decoration, resolvedDecorationMode(*decoration, m_titleBarMode.value_or(config().appearance.titleBar.mode))
      );
    }
  }

  void ViewChrome::syncXdgDecorationMode(TitleBarMode mode) {
    if (m_xdgDecoration == nullptr || !m_xdgDecoration->toplevel->base->initialized) {
      return;
    }
    const auto resolved = resolvedDecorationMode(*m_xdgDecoration, mode);
    if (resolved != m_xdgDecoration->scheduled_mode) {
      wlr_xdg_toplevel_decoration_v1_set_mode(m_xdgDecoration, resolved);
    }
  }

  void ViewChrome::setLegacyPreference(std::optional<bool> serverSide) {
    if (m_legacyPreference == serverSide) {
      return;
    }
    m_legacyPreference = serverSide;
    refreshTitleBar();
  }

  SsdFramePoint ViewChrome::pointAt(double lx, double ly) const {
    if (m_ssdFrame == nullptr) {
      return {};
    }
    double x = 0;
    double y = 0;
    if (!sceneNodePresentationCoords(&m_view.contentTree()->node, &x, &y)) {
      return {};
    }
    return m_ssdFrame->pointAt(lx - x, ly - y);
  }

  void ViewChrome::syncSsdFrame() {
    if (!m_view.mapped()) {
      return;
    }
    const int previousHeight = m_ssdFrame != nullptr ? m_ssdFrame->titleBarHeight() : 0;
    if (previousHeight != titleBarHeight()) {
      m_view.placementFactsChanged();
      m_events.changed(StateEvent::Windows);
    }
    if ((titleBarHeight() > 0 || !m_view.placement().tiled()) && m_ssdFrame == nullptr) {
      m_ssdFrame = std::make_unique<SsdFrame>(m_effectRegistry, parent(), TabLabelCache::shared(), m_view.sceneTree());
      // The backdrop node outlives the frame across remaps and mode changes; the new title fill belongs above it.
      if (wlr_scene_blur* backdrop = m_decoration.blurNode(); backdrop != nullptr) {
        wlr_scene_node_lower_to_bottom(&backdrop->node);
      }
    }
    if (m_ssdFrame == nullptr) {
      return;
    }
    const SizeHints hints = m_view.role().sizeHints();
    const bool fixed = hints.maxWidth > 0
        && hints.maxWidth == hints.minWidth
        && hints.maxHeight > 0
        && hints.maxHeight == hints.minHeight;
    m_ssdFrame->setTitle(m_view.role().title() != nullptr ? m_view.role().title() : "");
    m_ssdFrame->setResizable(!m_view.placement().tiled() && !m_view.attachment().utility());
    m_ssdFrame->setMaximizeEnabled(!fixed);
    syncTitleBarButtons();
    m_ssdFrame->setMaximized(m_view.role().scheduledMaximized() || m_view.maximize().floatingMaximized());
    m_ssdFrame->setFocused(m_view.focusChrome().focused());
    m_ssdFrame->setAlphas(alpha(), m_view.blur().alpha());
    m_ssdFrame->setStyle(m_titleBarStyle);
    m_ssdFrame->setColors(m_titleBarColors);
    applyBorderColors();
    m_ssdFrame->setBlurOptions(m_view.blur().options());
    m_ssdFrame->setBlurLive(m_view.drag().blurLive());
    const wlr_box content = m_view.presentation().box().width > 0 && m_view.presentation().box().height > 0
        ? m_view.presentation().box()
        : m_view.presentation().contentBox();
    layoutAttachment(content.width, content.height);
    wlr_scene_node_raise_to_top(&m_view.attachment().tree()->node);
  }

  void ViewChrome::syncTitleBarButtons() {
    if (m_ssdFrame == nullptr) {
      return;
    }
    const std::vector<TitleBarButton>& configured =
        m_titleBarButtons ? *m_titleBarButtons : config().appearance.titleBar.buttons;
    const bool canMinimize = m_view.minimize().eligible();
    std::array<TitleBarButton, kTitleBarButtonCount> shown{};
    size_t count = 0;
    for (const TitleBarButton button : configured) {
      if ((button != TitleBarButton::Minimize || canMinimize) && count < shown.size()) {
        shown[count++] = button;
      }
    }
    m_ssdFrame->setButtons(std::span(shown.data(), count));
  }

  bool ViewChrome::decorated() const { return m_decoration.bordersVisible(); }

  int ViewChrome::borderInset() const { return decorated() ? m_decoration.totalBorderWidth() : 0; }

  int ViewChrome::surfaceRadius() const {
    return decorated() && !m_view.role().scheduledFullscreen()
        ? nestedRadius(m_decoration.cornerRadius(), borderInset())
        : 0;
  }

  int ViewChrome::tuckedSurfaceRadius() const {
    // Tuck the arc slightly under an opaque border so their antialiased edges overlap instead of letting the backdrop
    // bleed through the seam.
    const int radius = surfaceRadius();
    return radius > 0 ? std::max(1, radius - std::min(opaqueBorderInset(), 2)) : 0;
  }

  int ViewChrome::opaqueBorderInset() const {
    if (!decorated() || m_view.role().scheduledFullscreen()) {
      return 0;
    }
    const auto& inner = m_view.focusChrome().innerColor().current();
    const auto& outer = m_view.focusChrome().outerColor().current();
    const float opacity = m_view.opacity().effective();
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

  void ViewChrome::applyBorderColors() {
    const auto& inner = m_view.focusChrome().innerColor().current();
    const auto& outer = m_view.focusChrome().outerColor().current();
    const float opacity = m_view.opacity().effective();
    m_decoration.setBorderRawColors(inner, outer, opacity);
    const int inset = opaqueBorderInset();
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setOpaqueBorderInset(inset);
    }
    if (m_attachment != nullptr) {
      m_attachment->setOpaqueBorderInset(inset);
    }
    if (m_surfaceOpaqueBorderInset != inset) {
      m_surfaceOpaqueBorderInset = inset;
      applyCornerRadius();
    }
  }

  SurfaceSize ViewChrome::contentSize() const {
    if (m_view.mapped() && m_view.presentation().size().width() > 0 && m_view.presentation().size().height() > 0) {
      return {.width = m_view.presentation().size().width(), .height = m_view.presentation().size().height()};
    }
    const wlr_box content = m_view.presentation().contentBox();
    return {.width = content.width, .height = content.height};
  }

  void ViewChrome::applyCornerRadius() {
    // Every buffer under the toplevel's surface tree is rounded against the complete frame, so the arc
    // lands on the window's corners whichever surface (main or subsurface) draws them. Popups are excluded: their
    // surface is its own root.
    const int radius = tuckedSurfaceRadius();
    // Layout targets, resize animations, and pending floating restores can lead committed geometry. Round the
    // presented frame while the client redraws.
    const SurfaceSize size = contentSize();
    const ChromeFrame chrome = frame();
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
        &m_view,
        radius,
        borderCorners(radius, chrome),
        size.width,
        size.height,
        chrome.borderExtension(),
        m_view.contentTree()->node.x,
        m_view.contentTree()->node.y,
    };
    wlr_scene_node_for_each_buffer(
        &m_view.contentTree()->node,
        [](wlr_scene_buffer* buffer, int sx, int sy, void* data) {
          auto* ctx = static_cast<Ctx*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface == nullptr
              || wlr_surface_get_root_surface(sceneSurface->surface) != ctx->view->role().surface()) {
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
    m_view.focusChrome().syncShade();
  }

  void ViewChrome::updateShadow() {
    // An unmap commit can carry a non-zero xdg window geometry; never re-enable the shadow while unmapped
    // (pinned by render/unmap_shadow_linger).
    if (!m_view.mapped() || m_view.role().scheduledFullscreen() || m_view.maximize().toEdges()) {
      m_decoration.hideShadow();
      return;
    }
    // Shadows follow the presented frame through layout changes, animations, and pending floating restores.
    const SurfaceSize size = contentSize();
    updateShadow(size.width, size.height);
  }

  void ViewChrome::updateShadow(int contentWidth, int contentHeight) {
    UMBRIEL_ZONE("View::updateShadow");
    const int borderTotal = borderInset();
    m_decoration.updateShadow(
        contentWidth, contentHeight, borderTotal, decorated() ? m_decoration.cornerRadius() : 0, frame().extension
    );
    m_decoration.setShadowAnimationSource(&m_view.contentTree()->node);
  }

  void ViewChrome::showBorders(bool enabled) {
    m_decoration.ensureBorders(m_view.contentTree());
    m_decoration.setBordersEnabled(enabled);
    updateBorderGeometry();
    applyCornerRadius();
    m_view.blur().update();
    updateShadow();
  }

  void ViewChrome::updateBorderGeometry() {
    const SurfaceSize size = contentSize();
    updateBorderGeometry(size.width, size.height);
  }

  void ViewChrome::updateBorderGeometry(int contentWidth, int contentHeight) {
    syncSsdFrame();
    m_decoration.updateBorderGeometry(contentWidth, contentHeight, frame());
    layoutAttachment(contentWidth, contentHeight);
  }

  void ViewChrome::setAttachment(std::unique_ptr<ViewChromeAttachment> attachment) {
    m_attachment = std::move(attachment);
    if (m_attachment == nullptr) {
      return;
    }
    m_attachment->setFocused(m_view.focusChrome().focused());
    m_attachment->setAlpha(alpha());
    m_attachment->setOpaqueBorderInset(opaqueBorderInset());
    if (m_contentWidth <= 0 || m_contentHeight <= 0) {
      const wlr_box content = m_view.presentation().contentBox();
      layoutAttachment(content.width, content.height);
    } else {
      layoutAttachment(m_contentWidth, m_contentHeight);
    }
    // Chrome joins the frame after the attachment tree, which must stay on top.
    wlr_scene_node_raise_to_top(&m_view.attachment().tree()->node);
  }

  void ViewChrome::layoutAttachment(int contentWidth, int contentHeight) {
    m_contentWidth = contentWidth;
    m_contentHeight = contentHeight;
    const DesktopOutput* output = m_view.currentOutput();
    ViewChromeGeometry geometry{
        .contentX = 0,
        .contentY = 0,
        .contentWidth = contentWidth,
        .contentHeight = contentHeight,
        .borderInset = borderInset(),
        .cornerRadius = m_view.maximize().toEdges() ? 0 : m_decoration.cornerRadius(),
        .titleBarHeight = titleBarHeight(),
        .scale = output != nullptr ? output->wlr()->scale : 1.0F,
        .suppressed = !m_view.mapped() || m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen(),
    };
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->layout(geometry);
    }
    geometry.suppressed = geometry.suppressed || m_view.maximize().toEdges();
    if (m_attachment != nullptr) {
      m_attachment->layout(geometry);
    }
  }

  wlr_scene_tree* ViewChrome::parent() const { return m_view.contentTree(); }

  float ViewChrome::alpha() const {
    return (m_view.fade().composited() ? 1.0F : m_view.opacity().fadeAlpha())
        * m_view.drag().opacity()
        * m_view.opacity().overviewOpacity();
  }

  void ViewChrome::applyRule(const ResolvedWindowRule& rule) {
    if (m_titleBarMode != rule.titleBar) {
      m_titleBarMode = rule.titleBar;
      refreshTitleBar();
    }
    syncXdgDecorationMode(rule.titleBar.value_or(config().appearance.titleBar.mode));
    if (m_titleBarButtons != rule.titleBarButtons) {
      m_titleBarButtons = rule.titleBarButtons;
      syncTitleBarButtons();
    }
    if (const AppearanceConfig::TitleBar style = resolveTitleBarStyle(config().appearance.titleBar, rule);
        m_titleBarStyle != style) {
      const bool heightChanged = m_titleBarStyle.height != style.height;
      m_titleBarStyle = style;
      if (m_ssdFrame != nullptr) {
        m_ssdFrame->setStyle(m_titleBarStyle);
      }
      if (heightChanged) {
        refreshTitleBar();
      }
    }
    if (const ColorsConfig::TitleBar colors = resolveTitleBarColors(config().colors.titleBar, rule);
        m_titleBarColors != colors) {
      m_titleBarColors = colors;
      if (m_ssdFrame != nullptr) {
        m_ssdFrame->setColors(m_titleBarColors);
      }
    }
  }

  int ViewChrome::ruledTitleBarHeight(const ResolvedWindowRule& rule) const {
    const AppearanceConfig::TitleBar& titleBar = config().appearance.titleBar;
    return wantsTitleBar(rule.titleBar.value_or(titleBar.mode)) ? rule.titleBarHeight.value_or(titleBar.height) : 0;
  }

  void ViewChrome::reloadConfig() {
    syncSsdFrame();
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->reloadConfig();
    }
    if (m_attachment != nullptr) {
      m_attachment->reloadConfig();
    }
  }

  void ViewChrome::createNodes() { m_decoration.createShadow(m_view.sceneTree()); }

  void ViewChrome::windowUnmapped() {
    m_ssdFrame.reset();
    m_decoration.setBordersEnabled(false);
    m_decoration.hideEffects();
  }

  void ViewChrome::destroyNodes() {
    m_attachment.reset();
    m_ssdFrame.reset();
    m_decoration.poolShadow(m_view.sceneTree(), nullptr, 0, 0, false);
  }

} // namespace umbriel
