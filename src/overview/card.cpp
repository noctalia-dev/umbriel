#include "overview/card.h"

#include "config/config.h"
#include "overview/preview_nodes.h"
#include "overview/window_mirror.h"
#include "overview/zoom.h"
#include "scene/background_effect.h"
#include "scene/border_rect.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "scene/ssd_frame.h"
#include "scene/surface_colors.h"
#include "scene/surface_shape.h"
#include "scene/update_batch.h"
#include "view/animation_rules.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <utility>

extern "C" {
#include <umbrielfx/render/effect.h>
}

namespace umbriel {

  namespace {
    int rounded(double value) { return static_cast<int>(std::lround(value)); }

    struct BorderWidths {
      float inner = 0;
      float outer = 0;
      float total() const { return inner + outer; }
    };

    BorderWidths scaledBorders(const View& view, double zoom) {
      const auto scaled = [zoom](int width) { return width > 0 ? static_cast<float>(width * zoom) : 0.0F; };
      return {
          .inner = scaled(view.chrome().decoration().borderWidth()),
          .outer = scaled(view.chrome().decoration().outerBorderWidth())
      };
    }

    wlr_scene_blur* frameBlur(const ViewChromeAttachment* chrome) {
      const auto* frame = dynamic_cast<const SsdFrame*>(chrome);
      return frame != nullptr ? frame->blurNode() : nullptr;
    }

    wlr_scene_node* nodeOf(wlr_scene_blur* blur) { return blur != nullptr ? &blur->node : nullptr; }

    void copySurface(wlr_scene_buffer* copy, const wlr_scene_buffer& source) {
      wlr_scene_node_set_position(&copy->node, source.node.x, source.node.y);
      if (source.dst_width > 0 && source.dst_height > 0) {
        wlr_scene_buffer_set_dest_size(copy, source.dst_width, source.dst_height);
      }
      if (source.src_box.width > 0 && source.src_box.height > 0) {
        wlr_scene_buffer_set_source_box(copy, &source.src_box);
      }
      wlr_scene_buffer_set_transform(copy, source.transform);
      wlr_scene_buffer_set_corner_radii(copy, source.corners);
      wlr_scene_buffer_set_corner_box(copy, &source.corner_box);
      wlr_scene_buffer_set_opacity(copy, source.opacity);
      wlr_scene_node_set_clip_region(&copy->node, wlr_scene_node_get_clip_region(&source.node));
      wlr_scene_buffer_copy_color(copy, &source);
    }
  } // namespace

  std::unique_ptr<OverviewCard> OverviewCard::create(
      const PreviewContext& context, View& view, const Parents& parents, std::function<void()> committed
  ) {
    Nodes nodes;
    nodes.tree = wlr_scene_tree_create(parents.cards);
    if (nodes.tree == nullptr) {
      return nullptr;
    }
    wlr_scene_node* root = &nodes.tree->node;
    if (parents.clipped) {
      nodes.clip = nodes.tree;
      nodes.tree = wlr_scene_tree_create(nodes.clip);
    }
    if (nodes.tree != nullptr) {
      nodes.surfaces = wlr_scene_tree_create(nodes.tree);
      (void)umbrielfx_scene_node_share_capture_policy(&nodes.tree->node, &view.sceneTree()->node);
    }
    if (nodes.surfaces != nullptr) {
      const std::array<float, 4> inner = premultipliedTint(view.chrome().decoration().borderColors().unfocused, 1.0);
      const std::array<float, 4> outer = premultipliedTint(view.chrome().decoration().borderColors().outer, 1.0);
      nodes.border = wlr_scene_border_create(nodes.tree, inner.data(), outer.data());
    }
    if (nodes.border == nullptr) {
      wlr_scene_node_destroy(root);
      return nullptr;
    }
    wlr_scene_border_set_continuous_sampling(nodes.border, true);
    std::unique_ptr<OverviewCard> card(new OverviewCard(context, view, nodes, parents.miniatures));
    card->m_mirror = std::make_unique<WindowMirror>(
        context.surfaces.colors, view, nodes.surfaces, card->m_miniature ? card->m_miniature->content() : nullptr,
        [raw = card.get(), committed = std::move(committed)] {
          // The source scene surface reconfigures on every commit. Refresh the passive buffer mirrors, then re-derive
          // their overview crop and scale.
          const SceneUpdateBatch batch(raw->m_tree->node);
          raw->m_mirror->sync();
          committed();
        }
    );
    return card;
  }

  OverviewCard::OverviewCard(const PreviewContext& context, View& view, const Nodes& nodes, wlr_scene_tree* miniatures)
      : m_context(context), m_view(view), m_clipTree(nodes.clip), m_tree(nodes.tree), m_surfaceTree(nodes.surfaces),
        m_border(nodes.border), m_blur(&context.scene.effects), m_badge(nodes.tree),
        m_controls(nodes.tree, view, context.icons) {
    if (miniatures != nullptr) {
      m_miniature.emplace(miniatures, view.sceneTree()->node);
    }
  }

  OverviewCard::~OverviewCard() {
    m_view.effectBindings().effects().detachNodes(
        &m_surfaceTree->node, &m_border->node, nodeOf(m_blur.node()), nodeOf(frameBlur(m_frame.get()))
    );
    // The mirror destroys its copies, and the chrome its nodes, so both go before the trees do.
    m_mirror.reset();
    m_miniature.reset();
    m_chrome.reset();
    m_frame.reset();
    destroyShadow();
    wlr_scene_node_destroy(node());
  }

  wlr_scene_node* OverviewCard::node() const { return &(m_clipTree != nullptr ? m_clipTree : m_tree)->node; }

  void OverviewCard::reparent(const Parents& parents) {
    // A hidden card may skip shadow layout; release its source-output shadow before changing owners.
    destroyShadow();
    wlr_scene_node_reparent(node(), parents.cards);
    if (m_miniature && parents.miniatures != nullptr) {
      m_miniature->moveTo(parents.miniatures);
    }
  }

  void OverviewCard::hold(double x, double y) {
    m_held = {.x = x, .y = y};
    m_presentedBox.x = x;
    m_presentedBox.y = y;
    m_box.x = rounded(x);
    m_box.y = rounded(y);
    wlr_scene_node_set_position(&m_tree->node, m_box.x, m_box.y);
    presentPreviewNode(&m_tree->node, m_box, m_presentedBox);
  }

  std::optional<wlr_fbox> OverviewCard::heldBox(double zoom) const {
    if (!m_held) {
      return std::nullopt;
    }
    const wlr_fbox world = m_view.motion().presentedBox();
    return wlr_fbox{m_held->x, m_held->y, std::max(1.0, world.width * zoom), std::max(1.0, world.height * zoom)};
  }

  bool OverviewCard::drawable(bool spread) const {
    const wlr_box geometry = m_view.presentation().contentBox();
    const wlr_box& world = m_view.presentation().box();
    // A tiled opener waiting for the arrange that places it is not showing yet, and a hidden tab shares its box with
    // the tab on show. Their cards follow.
    return geometry.width > 0
        && geometry.height > 0
        && world.width > 0
        && world.height > 0
        && (spread || !m_view.presentationSuppressed());
  }

  void OverviewCard::hide() {
    m_blur.hide();
    hideShadow();
    wlr_scene_node_set_enabled(&m_tree->node, false);
  }

  bool OverviewCard::shown() const { return m_tree->node.enabled; }

  bool OverviewCard::contains(double lx, double ly) const {
    return shown() && (!m_clip || boxContains(*m_clip, lx, ly)) && boxContains(m_presentedBox, lx, ly);
  }

  bool OverviewCard::closesAt(double lx, double ly) const {
    if (!shown() || (m_clip && !boxContains(*m_clip, lx, ly))) {
      return false;
    }
    return m_controls.closesAt(
        m_box.x + (lx - m_presentedBox.x) * m_box.width / m_presentedBox.width,
        m_box.y + (ly - m_presentedBox.y) * m_box.height / m_presentedBox.height
    );
  }

  void OverviewCard::layout(const CardLayout& layout) {
    const double z = layout.pose.zoom;
    const wlr_box geometry = m_view.presentation().contentBox();
    const wlr_box& world = m_view.presentation().box();
    wlr_scene_node_set_enabled(&m_tree->node, true);
    m_box = layout.pose.box;
    m_presentedBox = layout.pose.presented;
    const int width = m_box.width;
    const int height = m_box.height;
    wlr_scene_node_set_position(&m_tree->node, m_box.x, m_box.y);
    presentPreviewNode(&m_tree->node, m_box, m_presentedBox);
    if (m_clipTree != nullptr) {
      wlr_scene_tree_set_clip(m_clipTree, m_clip ? &*m_clip : nullptr);
    }
    layoutShadow(layout);
    const float presentedOpacity = m_view.opacity().effective() * layout.pose.opacity;

    ChromeFrame frame = m_view.chrome().frame();
    // The far edges scale from the content's origin, as the chrome's own do, so the two meet.
    frame.extension = {
        .top = rounded(frame.extension.top * z),
        .bottom = rounded((world.height + frame.extension.bottom) * z) - height,
        .left = rounded(frame.extension.left * z),
        .right = rounded((world.width + frame.extension.right) * z) - width,
    };
    const int opaqueBorderWidth = layoutBorder(layout, frame, presentedOpacity);
    layoutChrome(layout, presentedOpacity);

    // The badge and title pill draw unscaled, so they round by the overview's zoom: a spread card's own zoom varies
    // with its window's size.
    // The badge and close button sit at the top of the whole frame, over the title bar whose buttons fade out.
    const CardFrame controls{
        .box = m_box,
        .titleBarHeight = rounded(m_view.chrome().titleBarHeight() * z),
        .radius = rounded(m_view.chrome().decoration().cornerRadius() * layout.metrics.zoom),
    };
    m_badge.layout(layout, controls);

    const bool decorated = !m_view.role().currentFullscreen() && !m_view.maximize().toEdges();
    const BorderWidths borders = scaledBorders(m_view, z);
    const int surfaceRadius = nestedRadius(
        decorated ? rounded(m_view.chrome().decoration().cornerRadius() * z) : 0, rounded(borders.total())
    );
    // Tuck the surface arc slightly under an opaque border, matching live windows.
    const int clippedRadius = surfaceRadius > 0 ? std::max(1, surfaceRadius - std::min(opaqueBorderWidth, 2)) : 0;
    const auto* root = m_mirror->layout(
        layout.metrics.projection(),
        {.geometry = geometry,
         .width = width,
         .height = height,
         .frame = frame,
         .cornerRadius = clippedRadius,
         .bordered = m_border->node.enabled,
         .opacity = layout.pose.opacity}
    );
    if (root != nullptr) {
      m_blur.setAlpha(1.0F);
      auto options = m_view.blur().options();
      options.frameTop = options.frameTop > 0 ? controls.titleBarHeight : 0;
      // The card draws the committed geometry over the card box, so a client-requested region maps with that source.
      m_blur.update(
          m_tree, root->surface,
          {.node = {0, 0, width, height},
           .surface = geometry,
           .corners =
               options.frameTop > 0 ? corner_radii_all(clippedRadius) : seamCorners(surfaceRadius, frame.extension),
           .surfaceOpacity = root->buffer->opacity,
           .mask = root->buffer,
           .client = {.region = m_context.surfaces.backgroundEffects.region(root->surface), .source = geometry}},
          options
      );
    } else {
      m_blur.hide();
    }
    const float dim = layout.focused ? 0.0F : static_cast<float>(ruledDimUnfocused(m_view.rules().resolved()).dim);
    updatePreviewShade(
        m_surfaceTree, m_shade, m_box, seamCorners(clippedRadius, frame.extension),
        root != nullptr ? dim * presentedOpacity : 0.0F
    );
    m_controls.layout(layout, controls, m_badge.height());
  }

  // Returns how much of the ring hides what is drawn under it, in card pixels.
  int OverviewCard::layoutBorder(const CardLayout& layout, const ChromeFrame& frame, float opacity) {
    const double z = layout.pose.zoom;
    const bool decorated = !m_view.role().currentFullscreen() && !m_view.maximize().toEdges();
    const BorderWidths widths = scaledBorders(m_view, z);
    const bool visible = decorated && widths.total() > 0.0F;
    wlr_scene_node_set_enabled(&m_border->node, visible);
    if (!visible) {
      return 0;
    }
    const int padding = m_view.effectBindings().borderPadding();
    m_borderPadding = padding > 0 ? std::max(1, rounded(padding * z)) : 0;
    applyBorderGeometry(
        m_border,
        makeFrameRing(
            m_box.width, m_box.height, frame,
            {.outerRadius = rounded(m_view.chrome().decoration().cornerRadius() * z),
             .innerWidth = widths.inner,
             .outerWidth = widths.outer,
             .padding = m_borderPadding}
        ),
        widths.inner, widths.outer
    );
    const std::array<float, 4> innerColor = premultipliedTint(layout.borderColor, opacity);
    const std::array<float, 4> outerColor =
        premultipliedTint(m_view.chrome().decoration().borderColors().outer, opacity);
    wlr_scene_border_set_colors(m_border, innerColor.data(), outerColor.data());
    constexpr float kOverlapAlpha = 0.85F;
    if (widths.inner == 0.0F || innerColor[3] >= kOverlapAlpha) {
      return rounded(widths.inner + (outerColor[3] >= kOverlapAlpha ? widths.outer : 0.0F));
    }
    return 0;
  }

  void OverviewCard::layoutChrome(const CardLayout& layout, float opacity) {
    const wlr_box& world = m_view.presentation().box();
    const bool decorated = !m_view.role().currentFullscreen() && !m_view.maximize().toEdges();
    ViewChromeGeometry geometry{
        .contentX = 0,
        .contentY = 0,
        .contentWidth = world.width,
        .contentHeight = world.height,
        .borderInset = decorated
            ? m_view.chrome().decoration().borderWidth() + m_view.chrome().decoration().outerBorderWidth()
            : 0,
        .cornerRadius = m_view.maximize().toEdges() ? 0 : m_view.chrome().decoration().cornerRadius(),
        .titleBarHeight = m_view.chrome().titleBarHeight(),
        // Chrome snaps to the pixels of the output the card is drawn on, which a gathered spread card has left.
        .scale = layout.output.wlr()->scale,
        .suppressed = m_view.role().currentFullscreen(),
        .zoom = layout.pose.zoom,
    };
    const auto update = [&](const ViewChromeAttachment* live, std::unique_ptr<ViewChromeAttachment>& preview) {
      if (live == nullptr) {
        if (wlr_scene_blur* blur = frameBlur(preview.get())) {
          m_view.effectBindings().effects().detachNodes(nullptr, nullptr, &blur->node);
        }
        preview.reset();
        return;
      }
      if (preview == nullptr) {
        preview = live->makePreview(m_tree);
        if (m_blur.node() != nullptr) {
          wlr_scene_node_lower_to_bottom(&m_blur.node()->node);
        }
      }
      if (preview == nullptr) {
        return;
      }
      live->syncPreview(*preview);
      preview->setAlpha(opacity);
      preview->layout(geometry);
    };
    update(m_view.chrome().ssdFrame(), m_frame);
    if (auto* frame = dynamic_cast<SsdFrame*>(m_frame.get())) {
      // The card's title-bar buttons take no input: they fade out as the overview opens and back in as it closes.
      frame->setButtonAlpha(static_cast<float>(1.0 - layout.zoom.level()));
    }
    geometry.suppressed = geometry.suppressed || m_view.maximize().toEdges();
    update(m_view.chrome().attachment(), m_chrome);
  }

  void OverviewCard::hideShadow() {
    if (m_shadowTree != nullptr) {
      wlr_scene_node_set_enabled(&m_shadowTree->node, false);
    }
  }

  void OverviewCard::destroyShadow() {
    if (m_shadowTree != nullptr) {
      wlr_scene_node_destroy(&m_shadowTree->node);
    }
    m_shadowTree = nullptr;
    m_shadow = nullptr;
  }

  void OverviewCard::layoutShadow(const CardLayout& layout) {
    const wlr_scene_shadow* source = m_view.chrome().decoration().shadowNode();
    const float alpha = layout.pose.shadowAlpha;
    if (alpha <= 0.0F || source == nullptr || !source->node.enabled || m_held) {
      hideShadow();
      return;
    }
    wlr_scene_tree* parent =
        layout.shadowPool != nullptr && m_view.chrome().decoration().shadowPooled() ? layout.shadowPool : m_tree;
    if (m_shadowTree == nullptr) {
      m_shadowTree = wlr_scene_tree_create(parent);
      if (m_shadowTree == nullptr) {
        return;
      }
      (void)umbrielfx_scene_node_share_capture_policy(&m_shadowTree->node, &m_tree->node);
      m_shadow = wlr_scene_shadow_create(m_shadowTree, 0, 0, 0, 0.0F, source->color);
      if (m_shadow == nullptr) {
        destroyShadow();
        return;
      }
    } else if (m_shadowTree->node.parent != parent) {
      wlr_scene_node_reparent(&m_shadowTree->node, parent);
    }
    // Under the card the tree follows the card origin and sits below its content, the way the real container sits
    // under the frame; in the pool it carries the card origin itself.
    if (parent == m_tree) {
      wlr_scene_node_lower_to_bottom(&m_shadowTree->node);
      wlr_scene_node_set_position(&m_shadowTree->node, 0, 0);
      wlr_scene_node_set_fractional_transform(&m_shadowTree->node, 0, 0, 1, 1);
    } else {
      wlr_scene_node_set_position(&m_shadowTree->node, m_box.x, m_box.y);
      presentPreviewNode(&m_shadowTree->node, m_box, m_presentedBox);
    }
    wlr_scene_node_set_enabled(&m_shadowTree->node, true);

    const double zoom = layout.pose.zoom;
    const auto scaledCorner = [zoom](uint16_t value) {
      return static_cast<uint16_t>(std::lround(static_cast<double>(value) * zoom));
    };
    // The source hole is sized from the live view's integer content box. Map it into the card's local box so the
    // tree's fractional correction keeps the hole and content edges together, including during a live resize.
    const wlr_box& world = m_view.presentation().box();
    const double sx = static_cast<double>(m_box.width) / world.width;
    const double sy = static_cast<double>(m_box.height) / world.height;
    wlr_scene_node_set_position(&m_shadow->node, source->node.x, source->node.y);
    wlr_scene_shadow_set_size(m_shadow, source->width, source->height);
    wlr_scene_node_set_fractional_transform(
        &m_shadow->node, source->node.x * (sx - 1.0), source->node.y * (sy - 1.0), sx, sy
    );
    wlr_scene_shadow_set_blur_sigma(m_shadow, static_cast<float>(source->blur_sigma * zoom));
    wlr_scene_shadow_set_corner_radius(m_shadow, rounded(source->corner_radius * zoom));
    const float color[4] = {source->color[0], source->color[1], source->color[2], source->color[3] * alpha};
    wlr_scene_shadow_set_color(m_shadow, color);
    wlr_scene_shadow_set_clip_outset(m_shadow, rounded(source->clip_outset * zoom));
    const clipped_region& hole = source->clipped_region;
    wlr_scene_shadow_set_clipped_region(
        m_shadow,
        clipped_region{
            .area = hole.area,
            .corners =
                {
                    .top_left = scaledCorner(hole.corners.top_left),
                    .top_right = scaledCorner(hole.corners.top_right),
                    .bottom_right = scaledCorner(hole.corners.bottom_right),
                    .bottom_left = scaledCorner(hole.corners.bottom_left),
                },
            .inside = hole.inside,
        }
    );
  }

  void OverviewCard::syncEffects(bool focused, DesktopOutput* output, float scale) {
    const BorderEffectGate gate{
        .focused = focused,
        .allowUnfocused = m_view.rules().borderUnfocused(),
        .decorated = m_border->node.enabled && m_tree->node.enabled,
        .urgent = m_view.activation().urgent(),
        .fullscreen = m_view.role().scheduledFullscreen(),
    };
    m_view.effectBindings().syncCard({
        .target = m_tree,
        .border = &m_border->node,
        .surface = &m_surfaceTree->node,
        .backdrop = m_blur.node(),
        .titleBarBackdrop = frameBlur(m_frame.get()),
        .gate = &gate,
        .output = output,
        .scale = scale,
    });
  }

  void OverviewCard::rebuildDialogs() { m_mirror->rebuildDialogs(); }

  int OverviewCard::copySurfaces(wlr_scene_tree* parent) const {
    int copied = 0;
    for (const auto& entry : m_mirror->surfaces()) {
      const wlr_scene_buffer* source = entry->buffer;
      if (source == nullptr || source->buffer == nullptr || !source->node.enabled) {
        continue;
      }
      wlr_scene_buffer* copy = wlr_scene_buffer_create(parent, source->buffer);
      if (copy == nullptr) {
        continue;
      }
      copySurface(copy, *source);
      m_context.surfaces.colors.apply(entry->surface, copy);
      wlr_scene_buffer_set_filter_mode(copy, WLR_SCALE_FILTER_BILINEAR);
      wlr_scene_buffer_set_continuous_sampling(copy, true);
      wlr_scene_buffer_set_sampling_reference_size(
          copy, source->sampling_reference_width, source->sampling_reference_height
      );
      ++copied;
    }
    return copied;
  }

  std::optional<CloseSnapshotCapture>
  OverviewCard::snapshot(const wlr_box& clip, const std::array<float, 4>& borderColor) const {
    // Takes the card's place in the stack, so a closing tile fades under the floating cards as the live one sat.
    wlr_scene_tree* snapshot = wlr_scene_tree_create(m_tree->node.parent);
    if (snapshot == nullptr) {
      return std::nullopt;
    }
    wlr_scene_node_place_above(&snapshot->node, &m_tree->node);
    const auto discard = [snapshot] -> std::optional<CloseSnapshotCapture> {
      wlr_scene_node_destroy(&snapshot->node);
      return std::nullopt;
    };
    if (!umbrielfx_scene_node_share_capture_policy(&snapshot->node, &m_tree->node)) {
      return discard();
    }
    if (clip.width > 0 && clip.height > 0) {
      wlr_scene_tree_set_clip(snapshot, &clip);
    }

    // Keep the output clip fixed while the copied local geometry inherits the card's presentation.
    wlr_scene_tree* presentation = wlr_scene_tree_create(snapshot);
    if (presentation == nullptr) {
      return discard();
    }
    wlr_scene_node_set_position(&presentation->node, m_tree->node.x, m_tree->node.y);
    if (!wlr_scene_node_copy_fractional_transform_for_snapshot(&presentation->node, &m_tree->node)) {
      return discard();
    }

    // The copied surfaces keep the card's window and overlay slots, with time frozen, on a tree of their own.
    wlr_scene_tree* surfaces = wlr_scene_tree_create(presentation);
    if (surfaces == nullptr) {
      return discard();
    }
    wlr_scene_node_set_position(&surfaces->node, m_surfaceTree->node.x, m_surfaceTree->node.y);
    const int copied = copySurfaces(surfaces);
    if (copied == 0) {
      wlr_scene_node_destroy(&surfaces->node);
    } else {
      if (m_shade != nullptr && m_shade->node.enabled) {
        wlr_scene_rect* shade = nullptr;
        updatePreviewShade(
            surfaces, shade, {0, 0, m_shade->width, m_shade->height}, m_shade->corners, m_shade->color[3]
        );
      }
      if (m_view.effectBindings().effects().needsSurface()) {
        wlr_scene_node_copy_animations_for_snapshot(&surfaces->node, &m_surfaceTree->node);
      }
    }

    if (const auto* frame = dynamic_cast<const SsdFrame*>(m_frame.get())) {
      if (auto* chrome = wlr_scene_tree_create(presentation)) {
        frame->snapshot(chrome);
      }
    }
    std::vector<BorderSnapshot> borders;
    if (m_border->node.enabled) {
      snapshotBorder(
          presentation, {.border = *m_border, .effect = m_border->node, .x = m_border->node.x, .y = m_border->node.y},
          {
              .innerColor = borderColor,
              .outerColor = m_view.chrome().decoration().borderColors().outer,
              .innerWidth = m_view.chrome().decoration().borderWidth(),
              .outerWidth = m_view.chrome().decoration().outerBorderWidth(),
              .cornerRadius = m_view.chrome().decoration().cornerRadius(),
              .padding = m_borderPadding,
          },
          m_view.opacity().effective(), borders
      );
    }
    if (copied == 0 && borders.empty()) {
      return discard();
    }
    wlr_scene_node_copy_animations_for_snapshot(&snapshot->node, &m_tree->node);
    // The frozen card owns its captured geometry and windows_out lifecycle. Retain an interrupted windows_in effect,
    // but do not carry the live card's windows_move effect into the close snapshot.
    wlr_scene_node_set_animation(&snapshot->node, static_cast<unsigned>(AnimationEvent::WindowsMove), nullptr, nullptr);
    return CloseSnapshotCapture{.tree = snapshot, .content = presentation, .borders = std::move(borders), .box = m_box};
  }

} // namespace umbriel
