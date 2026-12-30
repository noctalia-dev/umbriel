#include "overview/overview.h"

#include "overview/app_icons.h"
#include "overview/preview_geometry.h"
extern "C" {
#include <umbrielfx/render/effect.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/transform.h>
}

#include "config/config.h"
#include "core/color.h"
#include "core/log.h"
#include "core/tracy.h"
#include "input/cursor.h"
#include "input/event_time.h"
#include "input/gesture_physics.h"
#include "input/gestures.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/layout.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "overview/shortcut_labels.h"
#include "scene/border_rect.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "scene/ssd_frame.h"
#include "scene/surface_shape.h"
#include "scene/text_buffer.h"
#include "scene/title_bar_icon.h"
#include "scene/update_batch.h"
#include "server/background_effect.h"
#include "server/color_manager.h"
#include "server/focus.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/drop_target.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <limits>
#include <linux/input-event-codes.h>
#include <format>
#include <ranges>
#include <tuple>
#include <vector>
#include <xkbcommon/xkbcommon.h>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_inventory.h"
#include "xwayland/xwayland.h"

namespace umbriel {

  namespace {
    constexpr Logger kLog("overview");
    // Pointer travel that promotes a middle- or right-button press into a pan; card drags use kDragThreshold.
    constexpr double kMiddleDragThreshold = 10.0;
    constexpr double kMiddleScrollStepPx = 105.0;

    // Overview progress over which the desktop's shadows and pinned windows fade, starting from the desktop.
    constexpr double kDesktopChromeFade = 0.1;
    // How much of the focused border color mixes into the unfocused one for a landing target that is not the live one.
    constexpr float kLandingTargetBlend = 0.4F;
    // Inset of a shortcut badge, close button, or title pill from the card edge it hugs.
    constexpr int kBadgeMargin = 6;
    // Width of the ring around the active or hovered workspace-strip miniature.
    constexpr int kStripFrame = 3;
    // A width no caption reaches, to measure one uncut. Pango widths are in 1/1024 pixel units in an int.
    constexpr int kUncutCaptionWidth = 1 << 16;

    // Offset of an item of `itemExtent` along a card edge at `origin` with `extent`: just far enough to clear
    // `clipStart`, the start of the usable area, never past the card's opposite inset, where a card scrolled out of
    // view keeps it.
    int clampedInset(int origin, int extent, int itemExtent, int clipStart) {
      return std::clamp(
          std::max(clipStart, origin) + kBadgeMargin - origin, kBadgeMargin, extent - itemExtent - kBadgeMargin
      );
    }

    std::array<float, 4> mixColor(const std::array<float, 4>& from, const std::array<float, 4>& to, float amount) {
      std::array<float, 4> out{};
      for (size_t index = 0; index < out.size(); ++index) {
        out[index] = std::lerp(from[index], to[index], amount);
      }
      return out;
    }

    // Shows `shade` as a black rect of `alpha` on top of `tree`, creating it on first use; hides it at zero alpha.
    void updateCardShade(
        wlr_scene_tree* tree, wlr_scene_rect*& shade, int width, int height, fx_corner_radii corners, float alpha
    ) {
      if (alpha <= 0.0F) {
        if (shade != nullptr) {
          wlr_scene_node_set_enabled(&shade->node, false);
        }
        return;
      }
      // Keep the surface visible to the scene even at maximum dimming.
      const std::array<float, 4> color{0.0F, 0.0F, 0.0F, std::min(alpha, 1.0F - 0x1p-24F)};
      if (shade == nullptr) {
        shade = wlr_scene_rect_create(tree, width, height, color.data());
        if (shade == nullptr) {
          return;
        }
        shade->accepts_input = false;
      }
      wlr_scene_rect_set_size(shade, width, height);
      wlr_scene_rect_set_color(shade, color.data());
      wlr_scene_rect_set_corner_radii(shade, corners);
      wlr_scene_node_raise_to_top(&shade->node);
      wlr_scene_node_set_enabled(&shade->node, true);
    }

    bool boxContains(const wlr_box& box, double x, double y) {
      return x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
    }

    bool boxContains(const wlr_fbox& box, double x, double y) {
      return x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
    }

    void setDesktopSamplingReference(
        wlr_scene_buffer* mirror, wlr_scene_buffer* source, const wlr_box& outputBox, double scale,
        int outputPixelWidth, int outputPixelHeight
    ) {
      if (source == nullptr) {
        wlr_scene_buffer_set_sampling_reference_size(mirror, 0, 0);
        return;
      }
      wlr_box logical{};
      wlr_scene_node_coords(&source->node, &logical.x, &logical.y);
      if (source->dst_width > 0 && source->dst_height > 0) {
        logical.width = source->dst_width;
        logical.height = source->dst_height;
      } else {
        if (source->buffer == nullptr) {
          wlr_scene_buffer_set_sampling_reference_size(mirror, 0, 0);
          return;
        }
        logical.width = source->buffer->width;
        logical.height = source->buffer->height;
        wlr_output_transform_coords(source->transform, &logical.width, &logical.height);
      }
      wlr_fbox presented{};
      wlr_scene_node_get_presentation_box(&source->node, &logical, &presented);
      const auto edge = [scale](double value, int origin, int extent, int pixels) {
        return value == origin + extent ? static_cast<double>(pixels) : std::round((value - origin) * scale);
      };
      const double left = std::round((presented.x - outputBox.x) * scale);
      const double top = std::round((presented.y - outputBox.y) * scale);
      const double right = edge(presented.x + presented.width, outputBox.x, outputBox.width, outputPixelWidth);
      const double bottom = edge(presented.y + presented.height, outputBox.y, outputBox.height, outputPixelHeight);
      int width = std::max(0, static_cast<int>(right - left));
      int height = std::max(0, static_cast<int>(bottom - top));
      wlr_output_transform_coords(source->transform, &width, &height);
      wlr_scene_buffer_set_sampling_reference_size(mirror, width, height);
    }

    // wlr_scene_rect colors are premultiplied; straight alpha renders as an
    // over-bright wash (core/color.h).
    std::array<float, 4> tint(const std::array<float, 4>& base, double opacity) {
      std::array<float, 4> out{};
      // Overshooting curves push the overview progress past [0, 1].
      premultiplied(out.data(), base, static_cast<float>(std::clamp(opacity, 0.0, 1.0)));
      return out;
    }
    // A scene buffer's opaque region is in its destination coordinates, so a scaled copy of a surface needs the
    // surface's region scaled with it. Edges round inward: a pixel the opaque area only partly covers stays
    // see-through.
    void setScaledOpaqueRegion(
        wlr_scene_buffer* buffer, const pixman_region32_t& source, int sourceWidth, int sourceHeight,
        const wlr_fbox& destination
    ) {
      std::vector<pixman_box32_t> boxes;
      if (sourceWidth > 0 && sourceHeight > 0) {
        const double sx = destination.width / sourceWidth;
        const double sy = destination.height / sourceHeight;
        int count = 0;
        const pixman_box32_t* rects = pixman_region32_rectangles(&source, &count);
        boxes.reserve(count);
        for (int index = 0; index < count; ++index) {
          const auto x1 = static_cast<int>(std::ceil(destination.x + rects[index].x1 * sx));
          const auto y1 = static_cast<int>(std::ceil(destination.y + rects[index].y1 * sy));
          const auto x2 = static_cast<int>(std::floor(destination.x + rects[index].x2 * sx));
          const auto y2 = static_cast<int>(std::floor(destination.y + rects[index].y2 * sy));
          if (x2 > x1 && y2 > y1) {
            boxes.push_back({x1, y1, x2, y2});
          }
        }
      }
      // One validation pass: a union per rectangle is quadratic in the client's rectangle count.
      pixman_region32_t scaled;
      pixman_region32_init_rects(&scaled, boxes.data(), static_cast<int>(boxes.size()));
      wlr_scene_buffer_set_opaque_region(buffer, &scaled);
      pixman_region32_fini(&scaled);
    }

    void layoutWorkspaceBackground(
        wlr_scene_rect* background, const wlr_box& box, int radius, const std::array<float, 4>& color
    ) {
      if (background == nullptr) {
        return;
      }
      if (color[3] <= 0.001F) {
        wlr_scene_node_set_enabled(&background->node, false);
        return;
      }

      wlr_scene_node_set_enabled(&background->node, true);
      wlr_scene_node_set_position(&background->node, box.x, box.y);
      wlr_scene_rect_set_size(background, box.width, box.height);
      wlr_scene_rect_set_color(background, color.data());
      wlr_scene_rect_set_clipped_region(background, clipped_region_get_default());
      wlr_scene_rect_set_corner_radii(background, corner_radii_all(radius));
    }

    // Cards are pure output: hit testing runs off Overview's own boxes, so scene
    // input must never land on them (FocusManager::viewAt then sees layer surfaces only).
    bool rejectInput(wlr_scene_buffer* /*buffer*/, double* /*sx*/, double* /*sy*/) { return false; }

    char asciiLower(char character) {
      return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
    }

    char shortcutCharacter(uint32_t keysym) {
      if (keysym >= XKB_KEY_KP_0 && keysym <= XKB_KEY_KP_9) {
        return static_cast<char>('0' + (keysym - XKB_KEY_KP_0));
      }
      const xkb_keysym_t lowered = xkb_keysym_to_lower(keysym);
      return lowered >= 0x21 && lowered <= 0x7E ? static_cast<char>(lowered) : '\0';
    }

    bool shortcutStartsWith(std::string_view label, std::string_view prefix) {
      if (label.size() < prefix.size()) {
        return false;
      }
      for (size_t index = 0; index < prefix.size(); ++index) {
        if (asciiLower(label[index]) != prefix[index]) {
          return false;
        }
      }
      return true;
    }
  } // namespace

  Overview::Overview(Server& server)
      : m_server(&server), m_search(server.display(), server.seat()->wlr()->keyboard_state.events.focus_change) {
    m_server->registerAnimatable(this);
  }

  Overview::~Overview() {
    m_server->unregisterAnimatable(this);
    m_switcher.reset();
    m_zoomAnim.snap(0.0);
    teardown();
  }

  double Overview::settledZoom() { return std::clamp(config().overview.zoom, 0.1, 0.75); }

  double Overview::zoom() const { return 1.0 - m_progress * (1.0 - settledZoom()); }

  float Overview::desktopChromeAlpha() const {
    return static_cast<float>(std::clamp(1.0 - m_progress / kDesktopChromeFade, 0.0, 1.0));
  }

  double Overview::zoomPixelsPerUnit() const {
    if (m_spread) {
      // The tint and strip fade even without moving cards. At the closed end, hidden windows fade faster.
      const double alphaSteps = AnimatedValue::kAlphaQuantizationSteps / (m_closing ? kSpreadHiddenFade : 1.0);
      const double span = std::abs(m_targetProgress - m_progressFrom);
      return std::max(1.0, std::ceil(span * std::max(m_spreadZoomPixels, alphaSteps)));
    }
    // A point `d` along an output extent `E` sits at `base + d * z`, with `base` centering the preview, so it moves
    // at most E / 2 per unit of zoom. Neighbouring rows add a whole step, E * (1 + gap), but they only show near the
    // open end; a close ends with them off the output.
    const double rowFactor = m_targetProgress < m_progressFrom ? 0.5 : 1.5 + kPreviewRowGapFraction;
    double extent = 0.0;
    for (const auto& state : m_outputs) {
      wlr_box box{};
      wlr_output_layout_get_box(m_server->outputLayout(), state->output->wlr(), &box);
      extent = std::max(extent, std::max(box.width, box.height) * static_cast<double>(state->output->wlr()->scale));
    }
    const double zoomSpan = std::abs(m_targetProgress - m_progressFrom) * (1.0 - settledZoom());
    // Endpoint alignment can add one physical pixel of travel. Whole pixels per
    // unit keep the spring target (1.0) on the grid finishSpringTail rounds against.
    return std::ceil(zoomSpan * extent * rowFactor) + 1.0;
  }

  // -: geometry

  bool Overview::previewMetrics(const OutputState& state, const Server& server, double zoom, PreviewMetrics& out) {
    wlr_box outputBox{};
    wlr_output_layout_get_box(server.outputLayout(), state.output->wlr(), &outputBox);
    if (outputBox.width <= 0 || outputBox.height <= 0) {
      return false;
    }
    const WorkspaceGroup* group = state.output->workspaceGroup();
    out.outputBox = outputBox;
    out.usableBox = state.output->usableArea();
    if (out.usableBox.width <= 0 || out.usableBox.height <= 0) {
      out.usableBox = outputBox;
    }
    out.zoom = zoom;
    out.outputScale = state.output->wlr()->scale;
    wlr_output_transformed_resolution(state.output->wlr(), &out.outputPixelWidth, &out.outputPixelHeight);
    out.axis = group != nullptr ? group->workspaceAxis() : WorkspaceAxis::Vertical;
    const PreviewGrid grid =
        previewGrid(outputBox.width, outputBox.height, zoom, out.axis == WorkspaceAxis::Horizontal);
    out.previewW = grid.width;
    out.previewH = grid.height;
    out.gap = grid.gap;
    return true;
  }

  wlr_box Overview::previewBox(const PreviewMetrics& metrics, double workspaceScroll, size_t workspaceIndex) {
    return roundedPreviewBox(previewPresentationBox(metrics, workspaceScroll, workspaceIndex));
  }

  wlr_fbox
  Overview::previewPresentationBox(const PreviewMetrics& metrics, double workspaceScroll, size_t workspaceIndex) {
    const wlr_box& output = metrics.outputBox;
    return projectPreviewBox(
        metrics,
        {static_cast<double>(output.x), static_cast<double>(output.y), static_cast<double>(output.width),
         static_cast<double>(output.height)},
        workspaceScroll, workspaceIndex
    );
  }

  wlr_fbox Overview::projectPreviewBox(
      const PreviewMetrics& metrics, const wlr_fbox& world, double workspaceScroll, size_t workspaceIndex
  ) {
    return projectPreviewPresentationBox(previewProjection(metrics), world, workspaceScroll, workspaceIndex);
  }

  wlr_box Overview::roundedPreviewBox(const wlr_fbox& box) {
    return {
        static_cast<int>(std::lround(box.x)),
        static_cast<int>(std::lround(box.y)),
        std::max(1, static_cast<int>(std::lround(box.width))),
        std::max(1, static_cast<int>(std::lround(box.height))),
    };
  }

  void Overview::presentPreviewNode(wlr_scene_node* node, const wlr_box& box, const wlr_fbox& presented) {
    if (!wlr_scene_node_set_fractional_transform(
            node, presented.x - box.x, presented.y - box.y, presented.width / box.width, presented.height / box.height
        )) {
      kLog.error("failed to store fractional overview presentation");
    }
  }

  PreviewProjection Overview::previewProjection(const PreviewMetrics& metrics) {
    return {
        .outputBox = metrics.outputBox,
        .zoom = metrics.zoom,
        .overviewZoom = settledZoom(),
        .outputScale = metrics.outputScale,
        .outputPixelWidth = metrics.outputPixelWidth,
        .outputPixelHeight = metrics.outputPixelHeight,
        .horizontal = metrics.axis == WorkspaceAxis::Horizontal,
    };
  }

  void Overview::finishRowScrollSpringTail(OutputState& state, const PreviewMetrics& metrics) const {
    const PreviewProjection projection = previewProjection(metrics);
    const wlr_box& output = metrics.outputBox;
    const wlr_fbox background{
        static_cast<double>(output.x),
        static_cast<double>(output.y),
        static_cast<double>(output.width),
        static_cast<double>(output.height),
    };

    // Row spacing has a different rounding phase from the centered previews and
    // cards. Check their edges across the spring's entire remaining excursion.
    const auto edgesSettled = [&](double target, double remaining) {
      for (size_t index = 0; index < state.workspaceBackgrounds.size(); ++index) {
        if (!previewRowEdgesSettled(projection, background, index, target, remaining)) {
          return false;
        }
      }
      for (const auto& card : state.cards) {
        if (card.get() == m_dragCard || card->tree == nullptr || !card->tree->node.enabled) {
          continue;
        }
        if (!previewRowEdgesSettled(
                projection, card->view->fractionalPresentedBox(), card->workspaceIndex, target, remaining
            )) {
          return false;
        }
      }
      return true;
    };
    static_cast<void>(
        finishPreviewRowScrollSpringTail(state.rowScroll, projection, m_zoomAnim.animating(), edgesSettled)
    );
  }

  Overview::CardPose Overview::workspaceCardPose(
      const Card& card, const PreviewMetrics& metrics, double workspaceScroll, const wlr_box& world
  ) const {
    const double z = metrics.zoom;
    const int contentW = std::max(1, static_cast<int>(std::lround(world.width * z)));
    const int contentH = std::max(1, static_cast<int>(std::lround(world.height * z)));
    CardPose pose;
    pose.zoom = z;
    pose.opacity = &card == m_dragCard ? static_cast<float>(config().appearance.dragOpacity) : 1.0F;
    pose.shadowAlpha = desktopChromeAlpha();
    const wlr_fbox fractionalWorld = card.view->fractionalPresentedBox();
    wlr_fbox presented{};
    if (&card == m_dragCard) {
      // The drag owns the card origin; only the scale still tracks progress.
      presented = {
          m_dragPointerX - m_dragOffsetX,
          m_dragPointerY - m_dragOffsetY,
          std::max(1.0, fractionalWorld.width * z),
          std::max(1.0, fractionalWorld.height * z),
      };
    } else {
      presented = projectPreviewBox(metrics, fractionalWorld, workspaceScroll, card.workspaceIndex);
    }
    // Chrome and surfaces share the same rounded local size; the tree maps that
    // common geometry onto the pixel-aligned presentation endpoints.
    pose.box = {
        static_cast<int>(std::lround(presented.x)),
        static_cast<int>(std::lround(presented.y)),
        contentW,
        contentH,
    };
    pose.presented = presented;
    // No clip: cards overhang their preview by design, and the output's overview tree clip is what keeps them off the
    // neighbouring monitor.
    return pose;
  }

  Output* Overview::cardOutput(const Card& card) const {
    return m_spread && config().overview.spread.allOutputs && m_spreadOutput != nullptr ? m_spreadOutput
                                                                                        : card.owner->output;
  }

  wlr_scene_tree* Overview::cardParent(OutputState& state) const { return m_spread ? m_spreadTree : state.tree; }

  void Overview::layoutCard(Card& card, const PreviewMetrics& metrics, double workspaceScroll, const View* liveTarget) {
    View* view = card.view;
    const auto hide = [&card] {
      card.blur.hide();
      if (card.shadowTree != nullptr) {
        wlr_scene_node_set_enabled(&card.shadowTree->node, false);
      }
      wlr_scene_node_set_enabled(&card.tree->node, false);
    };
    const wlr_box geometry = view->committedContentBox();
    if (geometry.width <= 0 || geometry.height <= 0) {
      hide();
      syncCardEffects(card);
      return;
    }
    wlr_scene_node_set_enabled(&card.tree->node, true);
    // A tiled opener waiting for the arrange that places it is not showing yet, and a hidden tab shares its box with
    // the tab on show. Their cards follow.
    if (view->presentationSuppressed() && !m_spread) {
      hide();
      syncCardEffects(card);
      return;
    }

    const wlr_box& world = view->presentedBox();
    if (world.width <= 0 || world.height <= 0) {
      hide();
      syncCardEffects(card);
      return;
    }
    const CardPose pose =
        m_spread ? spreadCardPose(card, metrics, world) : workspaceCardPose(card, metrics, workspaceScroll, world);
    const double z = pose.zoom;
    card.box = pose.box;
    card.presentedBox = pose.presented;
    const int contentW = card.box.width;
    const int contentH = card.box.height;
    wlr_scene_node_set_position(&card.tree->node, card.box.x, card.box.y);
    presentPreviewNode(&card.tree->node, card.box, card.presentedBox);
    if (card.spread.clipTree != nullptr) {
      wlr_scene_tree_set_clip(card.spread.clipTree, card.spread.clip ? &*card.spread.clip : nullptr);
    }
    const float cardOpacity = pose.opacity;
    layoutCardShadow(card, z, pose.shadowAlpha);
    const float presentedOpacity = view->presentedOpacity() * cardOpacity;

    ChromeFrame cardFrame = view->chromeFrame();
    // The far edges scale from the content's origin, as the chrome's own do, so the two meet.
    cardFrame.extension = {
        .top = static_cast<int>(std::lround(cardFrame.extension.top * z)),
        .bottom = static_cast<int>(std::lround((world.height + cardFrame.extension.bottom) * z)) - contentH,
        .left = static_cast<int>(std::lround(cardFrame.extension.left * z)),
        .right = static_cast<int>(std::lround((world.width + cardFrame.extension.right) * z)) - contentW,
    };
    const int borderWidth = view->decorationBorderWidth();
    const int outerBorderWidth = view->decorationOuterBorderWidth();
    const int total = borderWidth + outerBorderWidth;
    const bool decorated = !view->currentFullscreen() && !view->maximizedToEdges();
    const int scaledRadius = static_cast<int>(std::lround(view->decorationCornerRadius() * z));
    const int outerRadius = decorated ? scaledRadius : 0;
    const auto scaledWidthF = [z](int width) { return width > 0 ? static_cast<float>(width * z) : 0.0F; };
    const auto scaledWidth = [z](int width) {
      return width > 0 ? std::max(1, static_cast<int>(std::lround(width * z))) : 0;
    };
    const float innerWidth = scaledWidthF(borderWidth);
    const float outerWidth = scaledWidthF(outerBorderWidth);
    const int surfaceRadius = nestedRadius(outerRadius, static_cast<int>(std::lround(innerWidth + outerWidth)));
    const bool borderVisible = decorated && innerWidth + outerWidth > 0.0F;
    wlr_scene_node_set_enabled(&card.border->node, borderVisible);
    int opaqueBorderWidth = 0;
    if (borderVisible) {
      card.borderPadding = scaledWidth(view->borderEffectPadding());
      applyBorderGeometry(
          card.border,
          makeFrameRing(contentW, contentH, cardFrame, outerRadius, innerWidth, outerWidth, card.borderPadding),
          innerWidth, outerWidth
      );
      const std::array<float, 4> innerColor = tint(cardBorderColor(card, liveTarget), presentedOpacity);
      const std::array<float, 4> outerColor = tint(view->borderColors().outer, presentedOpacity);
      wlr_scene_border_set_colors(card.border, innerColor.data(), outerColor.data());
      constexpr float kOverlapAlpha = 0.85F;
      if (innerWidth == 0.0F || innerColor[3] >= kOverlapAlpha) {
        const float opaqueThickness = innerWidth + (outerColor[3] >= kOverlapAlpha ? outerWidth : 0.0F);
        opaqueBorderWidth = static_cast<int>(std::lround(opaqueThickness));
      }
    }
    layoutCardChrome(card, world, decorated ? total : 0, z, presentedOpacity);
    syncCardEffects(card);

    // The badge and title pill draw unscaled, so they round by the overview's zoom: a spread card's own zoom varies
    // with its window's size.
    const int controlRadius = static_cast<int>(std::lround(view->decorationCornerRadius() * metrics.zoom));
    // The badge and close button sit at the top of the whole frame, over the title bar whose buttons fade out.
    const int titleBarH = static_cast<int>(std::lround(view->titleBarHeight() * z));
    if (card.badge != nullptr) {
      // Overshooting curves can push m_progress past [0, 1] and wlr_scene_buffer_set_opacity asserts.
      const auto badgeAlpha = static_cast<float>(std::clamp(m_progress, 0.0, 1.0));
      const bool matched = card.shortcutMatched != SIZE_MAX;
      const bool fits =
          contentW >= card.badgeWidth + 2 * kBadgeMargin && contentH + titleBarH >= card.badgeHeight + 2 * kBadgeMargin;
      const bool badgeOn = !card.shortcut.empty()
          && matched
          && fits
          && !m_closing
          && &card != m_dragCard
          && &card != m_spreadDragCard
          && badgeAlpha > 0.01F;
      wlr_scene_node_set_enabled(&card.badge->node, badgeOn);
      if (badgeOn) {
        // The badge hugs the card's top-left corner, the only corner the output clip or the top/overlay exclusive
        // zones can hide. On each axis it slides just far enough to clear the start of the usable area, never past
        // the card's opposite inset, where a card scrolled out of view keeps it. `fits` keeps the card-local bounds
        // ordered.
        wlr_scene_node_set_position(
            &card.badge->node,
            m_spread ? kBadgeMargin : clampedInset(card.box.x, contentW, card.badgeWidth, metrics.usableBox.x),
            (m_spread
                 ? kBadgeMargin
                 : clampedInset(card.box.y - titleBarH, contentH + titleBarH, card.badgeHeight, metrics.usableBox.y))
                - titleBarH
        );
        wlr_scene_buffer_set_opacity(card.badgeText, badgeAlpha);
        const std::array<float, 4> background = tint(card.badgeBackground, badgeAlpha);
        wlr_scene_rect_set_color(card.badgeRect, background.data());
        wlr_scene_rect_set_corner_radius(
            card.badgeRect, std::min(controlRadius, std::min(card.badgeWidth, card.badgeHeight) / 2)
        );
      }
    }

    // Tuck the surface arc slightly under an opaque border, matching live windows.
    const int cardSurfaceRadius = surfaceRadius > 0 ? std::max(1, surfaceRadius - std::min(opaqueBorderWidth, 2)) : 0;
    const bool hasRootBuffer = layoutCardSurfaces(
        card, metrics, geometry, cardFrame, surfaceRadius, cardSurfaceRadius, titleBarH, cardOpacity
    );
    const float dim =
        cardIsFocused(card, liveTarget) ? 0.0F : static_cast<float>(card.view->dimUnfocusedAnimation().dim);
    updateCardShade(
        card.surfaceTree, card.shade, contentW, contentH, seamCorners(cardSurfaceRadius, cardFrame.extension),
        hasRootBuffer ? dim * presentedOpacity : 0.0F
    );
    layoutCardControls(card, metrics, controlRadius, titleBarH);
  }

  bool Overview::layoutCardSurfaces(
      Card& card, const PreviewMetrics& metrics, const wlr_box& geometry, const ChromeFrame& cardFrame,
      int surfaceRadius, int cardSurfaceRadius, int titleBarHeight, float cardOpacity
  ) {
    View* view = card.view;
    const int contentW = card.box.width;
    const int contentH = card.box.height;
    // Every subsurface rounds against the same content box.
    const fx_corner_radii contentCorners = seamCorners(surfaceRadius, cardFrame.extension);
    const FrameExtension wrapped = cardFrame.borderExtension();
    const auto roundToCardBox = [&](wlr_scene_buffer* buffer) {
      const wlr_box cornerBox{
          -buffer->node.x - wrapped.left,
          -buffer->node.y - wrapped.top,
          contentW + wrapped.left + wrapped.right,
          contentH + wrapped.top + wrapped.bottom,
      };
      wlr_scene_buffer_set_corner_radii(buffer, borderCorners(cardSurfaceRadius, cardFrame));
      wlr_scene_buffer_set_corner_box(
          buffer,
          (cardSurfaceRadius > 0 || (card.border != nullptr && card.border->node.enabled)) ? &cornerBox : nullptr
      );
    };
    const double fx = static_cast<double>(contentW) / geometry.width;
    const double fy = static_cast<double>(contentH) / geometry.height;
    bool hasRootBuffer = false;
    for (const auto& entry : card.surfaces) {
      wlr_surface* surface = entry->surface;
      if (entry->buffer == nullptr) {
        continue;
      }
      // A client retires a subsurface with a null buffer, or by destroying its subsurface role. Either drops the
      // surface out of the commit walk; skipping its mirror would leave the last frame at the zoom it was laid out at.
      // A destroyed role emits no commit, so `mapped` catches it before the next walk does.
      if (!entry->inTree || !surface->mapped || surface->current.width <= 0 || surface->current.height <= 0) {
        wlr_scene_node_set_enabled(&entry->buffer->node, false);
        continue;
      }
      const float surfaceOpacity =
          entry->sourceBuffer != nullptr ? entry->sourceBuffer->opacity * cardOpacity : cardOpacity;
      setDesktopSamplingReference(
          entry->buffer, entry->sourceBuffer, metrics.outputBox, metrics.outputScale, metrics.outputPixelWidth,
          metrics.outputPixelHeight
      );
      wlr_scene_buffer_set_opacity(entry->buffer, surfaceOpacity);
      const pixman_region32_t* shape = entry->view->xwayland() ? m_server->xwayland()->surfaceShape(surface) : nullptr;
      int width = 0;
      int height = 0;
      viewSurfaceSize(entry->sourceBuffer, surface, &width, &height);
      if (!entry->isRoot) {
        wlr_box sub{
            card.box.x + static_cast<int>(std::lround((entry->sx - geometry.x) * fx)),
            card.box.y + static_cast<int>(std::lround((entry->sy - geometry.y) * fy)),
            std::max(1, static_cast<int>(std::lround(width * fx))),
            std::max(1, static_cast<int>(std::lround(height * fy))),
        };
        wlr_scene_node_set_enabled(&entry->buffer->node, true);
        wlr_scene_node_set_position(&entry->buffer->node, sub.x - card.box.x, sub.y - card.box.y);
        wlr_scene_buffer_set_dest_size(entry->buffer, sub.width, sub.height);
        applySurfaceShape(entry->buffer, surface, shape);
        roundToCardBox(entry->buffer);
        continue;
      }
      // Root surface: crop to the committed content box so CSD shadow padding never leaks into the thumbnail, then
      // scale the visible part of that region onto the card.
      wlr_fbox base{};
      wlr_surface_get_buffer_source_box(surface, &base);
      const double bx = base.width / width;
      const double by = base.height / height;
      wlr_fbox src{base.x + geometry.x * bx, base.y + geometry.y * by, geometry.width * bx, geometry.height * by};
      if (src.x < base.x) {
        src.width -= base.x - src.x;
        src.x = base.x;
      }
      if (src.y < base.y) {
        src.height -= base.y - src.y;
        src.y = base.y;
      }
      src.width = std::min(src.width, base.x + base.width - src.x);
      src.height = std::min(src.height, base.y + base.height - src.y);
      if (src.width <= 0 || src.height <= 0) {
        wlr_scene_node_set_enabled(&entry->buffer->node, false);
        continue;
      }
      wlr_scene_node_set_enabled(&entry->buffer->node, true);
      wlr_scene_node_set_position(&entry->buffer->node, 0, 0);
      wlr_scene_buffer_set_source_box(entry->buffer, &src);
      wlr_scene_buffer_set_dest_size(entry->buffer, contentW, contentH);
      applySurfaceShape(entry->buffer, surface, shape);
      roundToCardBox(entry->buffer);
      const wlr_box blurBox{0, 0, contentW, contentH};
      if (switching()) {
        hasRootBuffer = true;
        continue;
      }
      // The card draws the committed geometry over the card box, so a client-requested region maps with that source.
      const pixman_region32_t* clientRegion = m_server->backgroundEffect() != nullptr && entry->isRoot
          ? m_server->backgroundEffect()->region(surface)
          : nullptr;
      card.blur.setAlpha(1.0F);
      auto blurOptions = view->blurOptions();
      blurOptions.frameTop = blurOptions.frameTop > 0 ? titleBarHeight : 0;
      const auto blurCorners = blurOptions.frameTop > 0 ? corner_radii_all(cardSurfaceRadius) : contentCorners;
      card.blur.update(
          card.tree, surface, blurBox, geometry, blurCorners, nullptr, blurOptions, entry->buffer->opacity,
          entry->buffer, ClientBlurRegion{.region = clientRegion, .source = geometry}
      );
      hasRootBuffer = true;
    }
    if (!hasRootBuffer) {
      card.blur.hide();
    }
    return hasRootBuffer;
  }

  AppIcons& Overview::appIcons() {
    if (!m_appIcons) {
      m_appIcons = std::make_unique<AppIcons>(*this, wl_display_get_event_loop(m_server->display()));
    }
    return *m_appIcons;
  }

  void Overview::refreshAppIcons(const View* changed) {
    if (switching()) {
      const SceneUpdateBatch batch(m_server->scene());
      for (const auto& tile : m_switcher->tiles) {
        if (!changed || tile->card.view == changed) {
          updateSwitchTile(*tile);
        }
      }
    } else if (m_spread) {
      // Hidden cards and a closing spread too: both can be shown again without another lookup.
      const SceneUpdateBatch batch(m_server->scene());
      for (const auto& state : m_outputs) {
        for (const auto& card : state->cards) {
          if (card->controls.appIcon && (!changed || card->view == changed)) {
            updateSpreadIcon(*card);
          }
        }
      }
    }
  }

  void Overview::updateSpreadIcon(Card& card) {
    auto& controls = card.controls;
    auto* image = appIcons().get(*card.view, controls.appIconPixels, false);
    if (!image || controls.appIcon->buffer != image) {
      wlr_scene_buffer_set_buffer(controls.appIcon, image);
    }
  }

  void Overview::layoutCardControls(Card& card, const PreviewMetrics& metrics, int radius, int titleBarHeight) {
    CardControls& controls = card.controls;
    // Overshooting curves can push m_progress past [0, 1] and wlr_scene_buffer_set_opacity asserts.
    const auto alpha = static_cast<float>(std::clamp(m_progress, 0.0, 1.0));
    const bool shown = !m_closing
        && &card != m_dragCard
        && &card != m_spreadDragCard
        && alpha > 0.01F
        && (!m_spread || card.spread.included);
    if (!shown) {
      if (controls.tree != nullptr) {
        wlr_scene_node_set_enabled(&controls.tree->node, false);
      }
      return;
    }
    if (controls.tree == nullptr) {
      controls.tree = wlr_scene_tree_create(card.tree);
      if (controls.tree == nullptr) {
        return;
      }
      // Both backgrounds first, so the glyph and title buffers created later draw above them.
      const float clear[4] = {};
      controls.closeBackground = wlr_scene_rect_create(controls.tree, 1, 1, clear);
      controls.captionBackground = wlr_scene_rect_create(controls.tree, 1, 1, clear);
    }
    wlr_scene_node_set_enabled(&controls.tree->node, true);
    wlr_scene_node_raise_to_top(&controls.tree->node);
    const int width = card.box.width;
    const int height = card.box.height;
    const double scale = std::max(1.0, std::ceil(static_cast<double>(cardOutput(card)->wlr()->scale)));
    const auto& colors = config().colors;

    // Close button, in the top corner opposite the shortcut badge, sized, rounded, and colored like the title-bar
    // close button. Like the badge it draws unzoomed.
    const auto& style = config().appearance.titleBar;
    const int closeSize = titleBarButtonDiameter(style.height, style.buttonSize);
    const int closeRadius = std::min(
        closeSize / 2, style.buttonCornerRadius >= 0 ? style.buttonCornerRadius : card.view->decorationCornerRadius()
    );
    const bool closeShown = config().overview.closeButtons
        && width >= 2 * closeSize + 3 * kBadgeMargin
        && height + titleBarHeight >= closeSize + 2 * kBadgeMargin;
    controls.closeShown = closeShown;
    const bool hovered = card.view == m_closeHoverView;
    const bool pressed = card.view == m_closePressView || (m_spreadClosePressed && m_pressCard == &card);
    const bool glyphShown = closeShown
        && (style.buttonGlyph == TitleBarButtonGlyph::Always
            || (style.buttonGlyph == TitleBarButtonGlyph::Hover && (hovered || pressed)));
    const auto& glyphColor = hovered || pressed ? colors.titleBar.closeGlyphHover : colors.titleBar.closeGlyph;
    const int pixels = static_cast<int>(std::lround(closeSize * scale));
    const TitleBarGlyph glyph = titleBarGlyph(closeSize, style.buttonGlyphSize, style.buttonGlyphStroke);
    if (glyphShown
        && (controls.closeIcon == nullptr
            || controls.closeIconPixels != pixels
            || controls.closeGlyph != glyph
            || controls.closeGlyphColor != glyphColor)) {
      wlr_buffer* buffer = renderTitleBarIcon(TitleBarButton::Close, pixels, glyphColor, glyph);
      if (buffer != nullptr) {
        if (controls.closeIcon == nullptr) {
          controls.closeIcon = wlr_scene_buffer_create(controls.tree, buffer);
          if (controls.closeIcon != nullptr) {
            controls.closeIcon->point_accepts_input = rejectInput;
          }
        } else {
          wlr_scene_buffer_set_buffer(controls.closeIcon, buffer);
        }
        wlr_buffer_drop(buffer);
        controls.closeIconPixels = pixels;
        controls.closeGlyph = glyph;
        controls.closeGlyphColor = glyphColor;
      }
    }
    const int closeX = width - closeSize - kBadgeMargin;
    // `closeShown` keeps the clamp bounds ordered.
    const int closeY =
        (m_spread || !closeShown
             ? kBadgeMargin
             : clampedInset(card.box.y - titleBarHeight, height + titleBarHeight, closeSize, metrics.usableBox.y))
        - titleBarHeight;
    controls.closeBox = {card.box.x + closeX, card.box.y + closeY, closeSize, closeSize};
    if (controls.closeBackground != nullptr) {
      wlr_scene_node_set_enabled(&controls.closeBackground->node, closeShown && style.buttonBackground);
      wlr_scene_rect_set_size(controls.closeBackground, closeSize, closeSize);
      wlr_scene_rect_set_corner_radius(controls.closeBackground, closeRadius);
      // Hover and press tint the button the way a title bar tints its own.
      const std::array<float, 4> background =
          tint(titleBarButtonFill(colors.titleBar.close, colors.titleBar.background, hovered, pressed), alpha);
      wlr_scene_rect_set_color(controls.closeBackground, background.data());
      wlr_scene_node_set_position(&controls.closeBackground->node, closeX, closeY);
    }
    if (controls.closeIcon != nullptr) {
      wlr_scene_node_set_enabled(&controls.closeIcon->node, glyphShown);
      wlr_scene_buffer_set_dest_size(controls.closeIcon, closeSize, closeSize);
      wlr_scene_node_set_position(&controls.closeIcon->node, closeX, closeY);
      wlr_scene_buffer_set_opacity(controls.closeIcon, alpha);
    }

    // Title pill along the bottom edge.
    const int maxWidth = width - 4 * kBadgeMargin;
    bool captionOn = config().overview.titles && maxWidth > 0;
    const char* title = card.view->title();
    const std::string text = title != nullptr ? title : "Window";
    if (captionOn) {
      std::string markup =
          std::format("<span foreground='{}'>{}</span>", rgbaHex(colors.textPrimary), escapeMarkup(text));
      const std::string& font = config().appearance.titleBar.font;
      const bool sameText = controls.caption != nullptr
          && markup == controls.captionMarkup
          && font == controls.captionFont
          && scale == controls.captionScale;
      const bool sameCut = maxWidth == controls.captionMaxWidth
          || (controls.captionUncutWidth <= maxWidth && controls.captionUncutWidth <= controls.captionMaxWidth);
      if (!sameText || !sameCut) {
        TextBufferParams params{
            .markup = std::move(markup),
            .font = font,
            .maxWidth = maxWidth,
            .padding = 0,
            .scale = scale,
            .ellipsize = true,
            .bgA = 0.0,
        };
        TextBufferResult rendered = renderTextBuffer(params);
        if (rendered.buffer != nullptr) {
          if (controls.caption == nullptr) {
            controls.caption = wlr_scene_buffer_create(controls.tree, rendered.buffer);
            if (controls.caption != nullptr) {
              controls.caption->point_accepts_input = rejectInput;
            }
          } else {
            wlr_scene_buffer_set_buffer(controls.caption, rendered.buffer);
          }
          wlr_buffer_drop(rendered.buffer);
          if (controls.caption != nullptr) {
            wlr_scene_buffer_set_dest_size(controls.caption, rendered.logicalWidth, rendered.logicalHeight);
          }
          if (!sameText) {
            params.maxWidth = kUncutCaptionWidth;
            controls.captionUncutWidth = measureTextBuffer(params).logicalWidth;
          }
          controls.captionMarkup = std::move(params.markup);
          controls.captionFont = font;
          controls.captionMaxWidth = maxWidth;
          controls.captionScale = scale;
        }
      }
    }
    captionOn = captionOn && controls.caption != nullptr;
    const int pillW = captionOn ? controls.caption->dst_width + 2 * kBadgeMargin : 0;
    const int pillH = captionOn ? controls.caption->dst_height + kBadgeMargin : 0;
    // Leave the top row to the badge and close button.
    captionOn = captionOn && height >= pillH + (closeShown ? closeSize : 0) + 3 * kBadgeMargin;
    if (controls.caption != nullptr) {
      wlr_scene_node_set_enabled(&controls.caption->node, captionOn);
    }
    if (controls.captionBackground != nullptr) {
      wlr_scene_node_set_enabled(&controls.captionBackground->node, captionOn);
    }
    if (m_spread && config().overview.spread.showAppIcon) {
      constexpr int maxSize = 48;
      const int top = std::max(card.badgeHeight, closeShown ? closeSize : 0) + 2 * kBadgeMargin;
      const int bottom = height - kBadgeMargin - (captionOn ? pillH + kBadgeMargin : 0);
      const int size = std::min({maxSize, width / 5, bottom - top});
      const bool fits = size >= 16;
      auto*& icon = controls.appIcon;
      if (fits && !icon) {
        icon = wlr_scene_buffer_create(controls.tree, nullptr);
        if (icon) {
          icon->point_accepts_input = rejectInput;
        }
      }
      if (icon) {
        wlr_scene_node_set_enabled(&icon->node, fits);
      }
      if (fits && icon) {
        // Animate the destination, keeping the source resolution fixed for this output.
        const int pixels = static_cast<int>(maxSize * scale);
        if (pixels != controls.appIconPixels) {
          controls.appIconPixels = pixels;
          updateSpreadIcon(card);
        }
        wlr_scene_buffer_set_dest_size(icon, size, size);
        wlr_scene_node_set_position(&icon->node, (width - size) / 2, bottom - size);
        wlr_scene_buffer_set_opacity(icon, alpha);
      }
    }
    if (!captionOn) {
      return;
    }
    const int pillX = (width - pillW) / 2;
    const int pillY = height - pillH - kBadgeMargin;
    if (controls.captionBackground != nullptr) {
      wlr_scene_rect_set_size(controls.captionBackground, pillW, pillH);
      wlr_scene_node_set_position(&controls.captionBackground->node, pillX, pillY);
      const std::array<float, 4> background = tint(colors.background, alpha);
      wlr_scene_rect_set_color(controls.captionBackground, background.data());
      wlr_scene_rect_set_corner_radius(controls.captionBackground, std::min(radius, pillH / 2));
    }
    wlr_scene_node_set_position(&controls.caption->node, pillX + kBadgeMargin, pillY + kBadgeMargin / 2);
    wlr_scene_buffer_set_opacity(controls.caption, alpha);
  }

  void Overview::layoutCardChrome(Card& card, const wlr_box& world, int borderInset, double zoom, float alpha) const {
    // Chrome snaps to the pixels of the output the card is drawn on, which a gathered spread card has left.
    const Output* output = card.owner != nullptr ? cardOutput(card) : nullptr;
    ViewChromeGeometry geometry{
        .contentX = 0,
        .contentY = 0,
        .contentWidth = world.width,
        .contentHeight = world.height,
        .borderInset = borderInset,
        .cornerRadius = card.view->maximizedToEdges() ? 0 : card.view->decorationCornerRadius(),
        .titleBarHeight = card.view->titleBarHeight(),
        .scale = output != nullptr ? output->wlr()->scale : 1.0F,
        .suppressed = card.view->currentFullscreen(),
        .zoom = zoom,
    };
    const auto update = [&](const ViewChromeAttachment* live, std::unique_ptr<ViewChromeAttachment>& preview) {
      if (live == nullptr) {
        if (const auto* frame = dynamic_cast<const SsdFrame*>(preview.get());
            frame != nullptr && frame->blurNode() != nullptr) {
          card.view->effects().detachNodes(nullptr, nullptr, &frame->blurNode()->node);
        }
        preview.reset();
        return;
      }
      if (preview == nullptr) {
        preview = live->makePreview(card.tree);
        if (card.blur.node() != nullptr) {
          wlr_scene_node_lower_to_bottom(&card.blur.node()->node);
        }
      }
      if (preview == nullptr) {
        return;
      }
      live->syncPreview(*preview);
      preview->setAlpha(alpha);
      preview->layout(geometry);
    };
    update(card.view->ssdFrame(), card.frame);
    if (auto* frame = dynamic_cast<SsdFrame*>(card.frame.get())) {
      // The card's title-bar buttons take no input: they fade out as the overview opens and back in as it closes.
      frame->setButtonAlpha(static_cast<float>(1.0 - std::clamp(m_progress, 0.0, 1.0)));
    }
    geometry.suppressed = geometry.suppressed || card.view->maximizedToEdges();
    update(card.view->chromeAttachment(), card.chrome);
  }

  void Overview::layoutCardShadow(Card& card, double zoom, float alpha) const {
    const wlr_scene_shadow* source = card.view->shadowNode();
    if (alpha <= 0.0F || source == nullptr || !source->node.enabled || &card == m_dragCard) {
      if (card.shadowTree != nullptr) {
        wlr_scene_node_set_enabled(&card.shadowTree->node, false);
      }
      return;
    }
    wlr_scene_tree* parent = !m_spread && card.view->shadowPooled() ? card.owner->tileShadows : card.tree;
    if (parent == nullptr) {
      if (card.shadowTree != nullptr) {
        wlr_scene_node_set_enabled(&card.shadowTree->node, false);
      }
      return;
    }
    if (card.shadowTree == nullptr) {
      card.shadowTree = wlr_scene_tree_create(parent);
      if (card.shadowTree == nullptr) {
        return;
      }
      (void)umbrielfx_scene_node_share_capture_policy(&card.shadowTree->node, &card.tree->node);
      card.shadow = wlr_scene_shadow_create(card.shadowTree, 0, 0, 0, 0.0F, source->color);
      if (card.shadow == nullptr) {
        destroyCardShadow(card);
        return;
      }
    } else if (card.shadowTree->node.parent != parent) {
      wlr_scene_node_reparent(&card.shadowTree->node, parent);
    }
    // Under the card the tree follows the card origin and sits below its content, the way the real container sits
    // under the frame; in the pool it carries the card origin itself.
    if (parent == card.tree) {
      wlr_scene_node_lower_to_bottom(&card.shadowTree->node);
      wlr_scene_node_set_position(&card.shadowTree->node, 0, 0);
      wlr_scene_node_set_fractional_transform(&card.shadowTree->node, 0, 0, 1, 1);
    } else {
      wlr_scene_node_set_position(&card.shadowTree->node, card.box.x, card.box.y);
      presentPreviewNode(&card.shadowTree->node, card.box, card.presentedBox);
    }
    wlr_scene_node_set_enabled(&card.shadowTree->node, true);

    const auto scaledCorner = [zoom](uint16_t value) {
      return static_cast<uint16_t>(std::lround(static_cast<double>(value) * zoom));
    };
    // The source hole is sized from the live view's integer content box. Map it
    // into the card's local box so the tree's fractional correction keeps the
    // hole and content edges together, including during a live resize.
    const wlr_box& world = card.view->presentedBox();
    const double sx = static_cast<double>(card.box.width) / world.width;
    const double sy = static_cast<double>(card.box.height) / world.height;
    wlr_scene_node_set_position(&card.shadow->node, source->node.x, source->node.y);
    wlr_scene_shadow_set_size(card.shadow, source->width, source->height);
    wlr_scene_node_set_fractional_transform(
        &card.shadow->node, source->node.x * (sx - 1.0), source->node.y * (sy - 1.0), sx, sy
    );
    wlr_scene_shadow_set_blur_sigma(card.shadow, static_cast<float>(source->blur_sigma * zoom));
    wlr_scene_shadow_set_corner_radius(card.shadow, static_cast<int>(std::lround(source->corner_radius * zoom)));
    const float color[4] = {source->color[0], source->color[1], source->color[2], source->color[3] * alpha};
    wlr_scene_shadow_set_color(card.shadow, color);
    wlr_scene_shadow_set_clip_outset(card.shadow, static_cast<int>(std::lround(source->clip_outset * zoom)));
    const clipped_region& hole = source->clipped_region;
    wlr_scene_shadow_set_clipped_region(
        card.shadow,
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

  void Overview::destroyCardShadow(Card& card) {
    if (card.shadowTree != nullptr) {
      wlr_scene_node_destroy(&card.shadowTree->node);
    }
    card.shadowTree = nullptr;
    card.shadow = nullptr;
  }

  void Overview::layoutOutput(OutputState& state) {
    UMBRIEL_ZONE("Overview::layoutOutput");
    PreviewMetrics metrics{};
    if (!previewMetrics(state, *m_server, zoom(), metrics)) {
      if (m_spread) {
        m_spreadZoomPixels = m_spreadReflowPixels = std::numeric_limits<double>::infinity();
      }
      return;
    }

    // Previews overhang the output by design (adjacent workspaces peek in). One clip on this output's overview tree
    // contains every card, ring, and workspace background, so none needs to trim its own geometry. The dragged card
    // is reparented out to the unclipped overview root, which is what lets it span outputs.
    wlr_scene_tree_set_clip(state.tree, &metrics.outputBox);
    if (state.backgroundBlur != nullptr) {
      wlr_scene_blur* blur = state.backgroundBlur;
      wlr_scene_node_set_enabled(&blur->node, m_progress > 0.001);
      wlr_scene_node_set_position(&blur->node, metrics.outputBox.x, metrics.outputBox.y);
      if (blur->width != metrics.outputBox.width || blur->height != metrics.outputBox.height) {
        wlr_scene_blur_set_size(blur, metrics.outputBox.width, metrics.outputBox.height);
      }
      // Blur alpha and strength are normalized to [0, 1]; clamp an overshooting progress.
      const auto level = static_cast<float>(std::clamp(m_progress, 0.0, 1.0));
      if (blur->alpha != level) {
        wlr_scene_blur_set_alpha(blur, level);
      }
      if (blur->strength != level) {
        wlr_scene_blur_set_strength(blur, level);
      }
    }

    wlr_scene_node_set_position(&state.backgroundTint->node, metrics.outputBox.x, metrics.outputBox.y);
    wlr_scene_rect_set_size(state.backgroundTint, metrics.outputBox.width, metrics.outputBox.height);
    const std::array<float, 4> backgroundTint = tint(config().colors.overview.backgroundTint, m_progress);
    // A fully transparent tint leaves the wallpaper untouched.
    wlr_scene_node_set_enabled(&state.backgroundTint->node, backgroundTint[3] > 0.001F);
    wlr_scene_rect_set_color(state.backgroundTint, backgroundTint.data());

    refreshDesktop(state);
    if (!m_spread) {
      layoutWorkspaceBackgrounds(state, metrics);
    }

    const View* liveTarget = liveTargetView();
    for (const auto& card : state.cards) {
      layoutCard(*card, metrics, state.rowScroll.current(), liveTarget);
    }
    if (m_spread) {
      // After the cards: each miniature derives from where layoutCard put its card's surfaces.
      layoutSpreadStrip(state, metrics);
      layoutSpreadBackground(state, metrics);
      for (const auto& card : state.cards) {
        layoutCardMini(*card, liveTarget);
      }
    }
  }

  int Overview::workspaceBackgroundRadius() const {
    // Workspace backgrounds round like windows at full size in both modes, growing in from the square desktop.
    return static_cast<int>(std::lround(config().appearance.cornerRadius * std::clamp(m_progress, 0.0, 1.0)));
  }

  void Overview::layoutWorkspaceBackgrounds(OutputState& state, const PreviewMetrics& metrics) const {
    const int radius = workspaceBackgroundRadius();
    for (size_t index = 0; index < state.workspaceBackgrounds.size(); ++index) {
      const wlr_fbox presented = previewPresentationBox(metrics, state.rowScroll.current(), index);
      layoutBackgroundRow(
          state.workspaceBackgrounds[index], metrics, roundedPreviewBox(presented), radius, false, presented
      );
    }
  }

  void Overview::layoutSpreadStrip(OutputState& state, const PreviewMetrics& metrics) {
    WorkspaceGroup* group = state.output->workspaceGroup();
    if (state.strip == nullptr || state.stripMinis == nullptr || group == nullptr) {
      return;
    }
    const SpreadStrip strip = spreadStripLayout(state, metrics);
    while (state.stripTiles.size() > strip.tiles.size()) {
      StripTile& tile = state.stripTiles.back();
      // The wallpaper copies go with the tree and drop out of their sources' mirrors.
      if (tile.background.tree != nullptr) {
        wlr_scene_node_destroy(&tile.background.tree->node);
      }
      if (tile.label != nullptr) {
        wlr_scene_node_destroy(&tile.label->node);
      }
      if (tile.hint != nullptr) {
        wlr_scene_node_destroy(&tile.hint->node);
      }
      state.stripTiles.pop_back();
    }
    if (state.stripTiles.size() < strip.tiles.size()) {
      while (state.stripTiles.size() < strip.tiles.size()) {
        StripTile tile;
        tile.background = createWorkspaceBackground(state);
        if (tile.background.tree != nullptr) {
          // Tiles live in the strip under the miniatures, so the whole strip stays below the wallpaper and cards.
          wlr_scene_node_reparent(&tile.background.tree->node, state.strip);
          wlr_scene_node_place_below(&tile.background.tree->node, &state.stripMinis->node);
          const float clear[4] = {};
          tile.frame = wlr_scene_rect_create(tile.background.tree, 1, 1, clear);
          if (tile.frame != nullptr) {
            wlr_scene_node_place_below(&tile.frame->node, &tile.background.content->node);
          }
          // Created after the output's miniature tree, so the fill tints the windows too.
          tile.hint = wlr_scene_rect_create(state.strip, 1, 1, clear);
        }
        state.stripTiles.push_back(std::move(tile));
      }
      syncDesktopMirrors(state);
    }

    const double alpha = std::clamp(m_progress, 0.0, 1.0);
    const double scale = std::max(1.0, std::ceil(static_cast<double>(state.output->wlr()->scale)));
    const auto& colors = config().colors;
    const PreviewProjection projection = previewProjection(metrics);
    const auto aligned = [&](const SpreadBox& box) {
      return alignPreviewBox(projection, {box.x, box.y, box.width, box.height});
    };
    for (size_t index = 0; index < state.stripTiles.size(); ++index) {
      StripTile& tile = state.stripTiles[index];
      tile.workspace = group->workspaceAt(index);
      tile.thumb = aligned(strip.tiles[index].thumb);
      const wlr_box thumb = roundedPreviewBox(tile.thumb);
      const wlr_fbox label = aligned(strip.tiles[index].label);
      tile.box = {tile.thumb.x, tile.thumb.y, tile.thumb.width, label.y + label.height - tile.thumb.y};
      const bool shown = alpha > 0.01 && tile.workspace != nullptr && tile.background.tree != nullptr;
      if (!shown) {
        if (tile.background.tree != nullptr) {
          wlr_scene_node_set_enabled(&tile.background.tree->node, false);
        }
        if (tile.label != nullptr) {
          wlr_scene_node_set_enabled(&tile.label->node, false);
        }
        if (tile.hint != nullptr) {
          wlr_scene_node_set_enabled(&tile.hint->node, false);
        }
        continue;
      }
      const double z = tile.thumb.width / metrics.outputBox.width;
      const int radius = static_cast<int>(std::lround(workspaceBackgroundRadius() * z));
      layoutBackgroundRow(tile.background, metrics, thumb, radius, true, tile.thumb, z);
      for (const auto& mirror : tile.background.mirrors) {
        wlr_scene_buffer_set_opacity(mirror->buffer, static_cast<float>(alpha));
      }

      const bool active = group->active() == tile.workspace;
      if (tile.frame != nullptr) {
        // The active workspace takes the focused border only when the grid shows that workspace alone; otherwise
        // its bold name is enough.
        const bool marked = active && !config().overview.spread.allWorkspaces;
        wlr_scene_node_set_enabled(&tile.frame->node, marked);
        if (marked) {
          const std::array<float, 4> color = tint(colors.border.focused, alpha);
          wlr_scene_rect_set_color(tile.frame, color.data());
          // A ring: the rect skips the thumb itself, so a translucent fill does not take on its color.
          wlr_scene_node_set_position(&tile.frame->node, -kStripFrame, -kStripFrame);
          wlr_scene_rect_set_size(tile.frame, thumb.width + 2 * kStripFrame, thumb.height + 2 * kStripFrame);
          wlr_scene_rect_set_corner_radius(tile.frame, radius + kStripFrame);
          wlr_scene_rect_set_clipped_region(
              tile.frame,
              clipped_region{
                  .area = {kStripFrame, kStripFrame, thumb.width, thumb.height},
                  .corners = corner_radii_all(radius),
                  .inside = false
              }
          );
        }
      }

      if (tile.hint != nullptr) {
        // Where a click or a dragged card lands, filled like the workspace overview's insert hint.
        const bool hovered = tile.workspace == m_stripHover;
        wlr_scene_node_set_enabled(&tile.hint->node, hovered);
        if (hovered) {
          const std::array<float, 4> color = tint(colors.insertHint, alpha);
          wlr_scene_node_set_position(&tile.hint->node, thumb.x, thumb.y);
          wlr_scene_rect_set_size(tile.hint, thumb.width, thumb.height);
          presentPreviewNode(&tile.hint->node, thumb, tile.thumb);
          wlr_scene_rect_set_color(tile.hint, color.data());
          wlr_scene_rect_set_corner_radius(tile.hint, radius);
        }
      }

      const std::string& name = tile.workspace->name();
      const std::string markup = std::format(
          "<span foreground='{}'{}>{}</span>", rgbaHex(colors.textPrimary), active ? " weight='bold'" : "",
          escapeMarkup(name.empty() ? std::to_string(tile.workspace->index() + 1) : name)
      );
      const int maxWidth = std::max(1, static_cast<int>(std::floor(label.width)));
      if (markup != tile.labelMarkup || maxWidth != tile.labelMaxWidth || scale != tile.labelScale) {
        TextBufferResult rendered = renderTextBuffer({
            .markup = markup,
            .font = config().appearance.titleBar.font,
            .maxWidth = maxWidth,
            .padding = 0,
            .scale = scale,
            .ellipsize = true,
            .bgA = 0.0,
        });
        if (rendered.buffer != nullptr) {
          if (tile.label == nullptr) {
            tile.label = wlr_scene_buffer_create(state.strip, rendered.buffer);
            if (tile.label != nullptr) {
              tile.label->point_accepts_input = rejectInput;
            }
          } else {
            wlr_scene_buffer_set_buffer(tile.label, rendered.buffer);
          }
          wlr_buffer_drop(rendered.buffer);
          if (tile.label != nullptr) {
            wlr_scene_buffer_set_dest_size(tile.label, rendered.logicalWidth, rendered.logicalHeight);
          }
          tile.labelMarkup = markup;
          tile.labelMaxWidth = maxWidth;
          tile.labelScale = scale;
        }
      }
      if (tile.label != nullptr) {
        const double width = tile.label->dst_width;
        // Identical label slots can differ by one physical pixel after alignment.
        const bool fits =
            width > 0 && tile.label->dst_height > 0 && tile.label->dst_height <= strip.tiles[index].label.height;
        wlr_scene_node_set_enabled(&tile.label->node, fits);
        if (!fits) {
          continue;
        }
        const double height = std::min<double>(tile.label->dst_height, label.height);
        const wlr_fbox text = alignPreviewBox(
            projection, {label.x + (label.width - width) / 2, label.y + (label.height - height) / 2, width, height}
        );
        const wlr_box box{
            static_cast<int>(std::lround(text.x)), static_cast<int>(std::lround(text.y)), tile.label->dst_width,
            tile.label->dst_height
        };
        wlr_scene_node_set_position(&tile.label->node, box.x, box.y);
        presentPreviewNode(&tile.label->node, box, text);
        wlr_scene_buffer_set_opacity(tile.label, static_cast<float>(alpha));
      }
    }
  }

  void Overview::layoutCardMini(Card& card, const View* liveTarget) const {
    if (card.miniContent == nullptr) {
      return;
    }
    const auto hide = [&card] { wlr_scene_node_set_enabled(&card.miniTree->node, false); };
    const OutputState& owner = *card.owner;
    const View* view = card.view;
    // A pinned window belongs to no single workspace; a minimized one or a hidden tab is not on show in it.
    if (card.workspaceIndex >= owner.stripTiles.size()
        || view->pinned()
        || view->presentationSuppressed()
        || card.tree == nullptr
        || !card.tree->node.enabled
        || card.box.width <= 0
        || card.box.height <= 0) {
      hide();
      return;
    }
    const StripTile& tile = owner.stripTiles[card.workspaceIndex];
    if (tile.background.tree == nullptr || !tile.background.tree->node.enabled) {
      hide();
      return;
    }
    wlr_box output{};
    wlr_output_layout_get_box(m_server->outputLayout(), owner.output->wlr(), &output);
    if (output.width <= 0 || output.height <= 0) {
      hide();
      return;
    }
    // Use thumbnail-local physical pixels so the clip and every miniature share the same edge grid.
    const double scale = owner.output->wlr()->scale;
    const wlr_box thumb =
        roundedPreviewBox({tile.thumb.x, tile.thumb.y, tile.thumb.width * scale, tile.thumb.height * scale});
    wlr_scene_node_set_enabled(&card.miniTree->node, true);
    wlr_scene_node_set_position(&card.miniTree->node, thumb.x, thumb.y);
    presentPreviewNode(&card.miniTree->node, thumb, tile.thumb);
    const wlr_box clip{0, 0, thumb.width, thumb.height};
    wlr_scene_tree_set_clip(card.miniTree, &clip);
    // Map the entire card-local surface stack at once so adjacent surfaces and the shade share edges.
    const wlr_fbox world = view->fractionalPresentedBox();
    const double sx = static_cast<double>(thumb.width) / output.width;
    const double sy = static_cast<double>(thumb.height) / output.height;
    const wlr_fbox miniBox = alignPreviewBox(
        {}, {(world.x - output.x) * sx, (world.y - output.y) * sy, world.width * sx, world.height * sy}
    );
    const wlr_box local{static_cast<int>(miniBox.x), static_cast<int>(miniBox.y), card.box.width, card.box.height};
    wlr_scene_node_set_position(&card.miniContent->node, local.x, local.y);
    presentPreviewNode(&card.miniContent->node, local, miniBox);
    const auto alpha = static_cast<float>(std::clamp(m_progress, 0.0, 1.0));
    bool hasRootBuffer = false;
    for (const auto& entry : card.surfaces) {
      wlr_scene_buffer* mini = entry->miniBuffer;
      if (mini == nullptr) {
        continue;
      }
      const wlr_scene_buffer* source = entry->buffer;
      const bool enabled = source != nullptr && source->node.enabled;
      wlr_scene_node_set_enabled(&mini->node, enabled);
      if (!enabled) {
        continue;
      }
      hasRootBuffer = hasRootBuffer || entry->isRoot;
      wlr_scene_node_set_position(&mini->node, source->node.x, source->node.y);
      wlr_scene_buffer_set_dest_size(mini, source->dst_width, source->dst_height);
      wlr_scene_buffer_set_source_box(mini, &source->src_box);
      const float opacity = entry->sourceBuffer != nullptr ? entry->sourceBuffer->opacity : 1.0F;
      wlr_scene_buffer_set_opacity(mini, alpha * opacity);
    }
    const float dim =
        cardIsFocused(card, liveTarget) ? 0.0F : static_cast<float>(card.view->dimUnfocusedAnimation().dim);
    updateCardShade(
        card.miniContent, card.miniShade, card.box.width, card.box.height, corner_radii_all(0),
        hasRootBuffer ? dim * alpha * view->presentedOpacity() : 0.0F
    );
  }

  Workspace* Overview::stripTileAt(double lx, double ly) const {
    for (const auto& state : m_outputs) {
      for (const StripTile& tile : state->stripTiles) {
        if (tile.workspace != nullptr
            && tile.background.tree != nullptr
            && tile.background.tree->node.enabled
            && boxContains(tile.box, lx, ly)) {
          return tile.workspace;
        }
      }
    }
    return nullptr;
  }

  void Overview::layoutBackgroundRow(
      const WorkspaceBackground& background, const PreviewMetrics& metrics, const wlr_box& full, int radius,
      bool roundToFull, const wlr_fbox& presented, double tileScale
  ) const {
    wlr_scene_node_set_enabled(&background.tree->node, true);
    // The spread inset and strip tiles carry their shadows and frames with them.
    const wlr_box local{0, 0, full.width, full.height};
    auto* node = roundToFull ? &background.tree->node : &background.content->node;
    wlr_scene_node_set_position(node, full.x, full.y);
    presentPreviewNode(node, full, presented);
    const auto scaledTile = [tileScale](int value) { return static_cast<int>(std::lround(value * tileScale)); };
    if (background.shadow != nullptr) {
      const auto& style = config().appearance.shadow;
      const auto shadow = config().colors.overview.shadow.value_or(config().colors.shadow);
      const int sigma = static_cast<int>(std::ceil(style.softness * tileScale));
      const int x = sigma - scaledTile(style.offsetX);
      const int y = sigma - scaledTile(style.offsetY);
      const wlr_box& anchor = roundToFull ? local : full;
      wlr_scene_node_set_position(&background.shadow->node, anchor.x - x, anchor.y - y);
      wlr_scene_shadow_set_size(background.shadow, full.width + sigma * 2, full.height + sigma * 2);
      wlr_scene_shadow_set_blur_sigma(background.shadow, static_cast<float>(sigma));
      wlr_scene_shadow_set_corner_radius(background.shadow, radius);
      const float color[4] = {
          shadow[0], shadow[1], shadow[2], shadow[3] * static_cast<float>(std::clamp(m_progress, 0.0, 1.0))
      };
      wlr_scene_shadow_set_color(background.shadow, color);
      wlr_scene_shadow_set_clipped_region(
          background.shadow,
          clipped_region{.area = {x, y, full.width, full.height}, .corners = corner_radii_all(radius), .inside = false}
      );
    }
    layoutWorkspaceBackground(
        background.fill, local, radius, tint(config().colors.overview.workspaceBackground, m_progress)
    );
    if (background.mirrors.empty()) {
      return;
    }
    // The preview is the viewport onto the mirrored stack: a partially anchored surface must not reach into the
    // gap between previews.
    wlr_scene_tree_set_clip(background.content, &local);
    const wlr_fbox wallpaper = roundToFull
        ? spreadWallpaperCover(previewProjection(metrics), local, presented)
        : wlr_fbox{0, 0, static_cast<double>(full.width), static_cast<double>(full.height)};
    const double fx = wallpaper.width / metrics.outputBox.width;
    const double fy = wallpaper.height / metrics.outputBox.height;
    for (const auto& mirror : background.mirrors) {
      wlr_box box{};
      const bool visible = desktopSourceBox(*mirror->source, box);
      wlr_scene_node_set_enabled(&mirror->buffer->node, visible);
      if (!visible) {
        continue;
      }
      setDesktopSamplingReference(
          mirror->buffer, desktopSourceBuffer(*mirror->source), metrics.outputBox, metrics.outputScale,
          metrics.outputPixelWidth, metrics.outputPixelHeight
      );
      const wlr_fbox mirrorBox{
          box.x * fx + wallpaper.x, box.y * fy + wallpaper.y, std::max(1.0, box.width * fx),
          std::max(1.0, box.height * fy)
      };
      const bool spansOutput = box.x <= 0
          && box.y <= 0
          && box.x + box.width >= metrics.outputBox.width
          && box.y + box.height >= metrics.outputBox.height;
      // Crop the texture, not the rounded viewport. A transform on an oversized mirror would also
      // transform its integer corner box, moving the arcs relative to the fill and shadow.
      const bool crop = roundToFull && spansOutput;
      const wlr_box destination = crop ? local : roundedPreviewBox(mirrorBox);
      const wlr_fbox viewport{0, 0, static_cast<double>(destination.width), static_cast<double>(destination.height)};
      auto* surface = mirror->source->surface;
      wlr_fbox sourceCrop{};
      if (crop) {
        sourceCrop = previewSourceCrop(mirrorBox, local, wlr_output_transform_invert(surface->current.transform));
      }
      wlr_scene_buffer_set_sampling_source_crop(mirror->buffer, crop ? &sourceCrop : nullptr);
      wlr_scene_node_set_position(&mirror->buffer->node, destination.x, destination.y);
      wlr_scene_buffer_set_dest_size(mirror->buffer, destination.width, destination.height);
      presentPreviewNode(&mirror->buffer->node, destination, crop ? viewport : mirrorBox);
      // Lets the scene skip the background beneath a wallpaper that declares itself opaque.
      setScaledOpaqueRegion(mirror->buffer, surface->opaque_region, box.width, box.height, crop ? mirrorBox : viewport);
      // Only a surface spanning the whole output takes the preview's rounding; a smaller one keeps its own edges.
      wlr_scene_buffer_set_corner_radii(mirror->buffer, corner_radii_all(spansOutput ? radius : 0));
      wlr_scene_buffer_set_corner_box(mirror->buffer, crop ? &local : nullptr);
    }
  }

  void Overview::applyPinnedOpacity(float alpha) const {
    // A window unpinned while the overview is up becomes a card, so it returns to full opacity underneath.
    for (const auto& view : m_server->registry().all()) {
      view->setOverviewOpacity(view->pinned() ? alpha : 1.0F);
    }
  }

  View* Overview::liveTargetView() const {
    if (m_spread) {
      return m_spreadSelected;
    }
    const Workspace* workspace = preferredWorkspace();
    return workspace != nullptr ? workspace->focusedView() : nullptr;
  }

  void Overview::activateLiveTarget() {
    if (View* target = liveTargetView()) {
      target->inputDelegate()->applySeatFocus(false, false);
    } else {
      m_server->focus().deactivateViews();
    }
  }

  void Overview::syncCardEffects(Card& card) {
    View* view = card.view;
    Workspace* workspace = view->workspace();
    const BorderEffectGate cardGate{
        .focused = m_spread ? view == m_spreadSelected
                            : workspace != nullptr && workspace->focusedView() == view && &card != m_dragCard,
        .allowUnfocused = view->borderUnfocused(),
        .decorated = card.border != nullptr && card.border->node.enabled && card.tree->node.enabled,
        .urgent = view->urgent(),
        .fullscreen = view->scheduledFullscreen(),
    };
    const auto* frame = dynamic_cast<const SsdFrame*>(card.frame.get());
    view->syncAnimationEffects(
        card.tree, card.border != nullptr ? &card.border->node : nullptr, &card.surfaceTree->node, &cardGate,
        cardOutput(card), static_cast<float>(m_spread ? card.spread.scale : zoom()), card.blur.node(),
        frame != nullptr ? frame->blurNode() : nullptr
    );
  }

  void Overview::refreshEffectBindings() {
    if (m_active) {
      syncCardEffects();
    }
  }

  void Overview::syncCardEffects() {
    for (const auto& state : m_outputs) {
      for (const auto& card : state->cards) {
        syncCardEffects(*card);
      }
    }
  }

  bool Overview::cardIsFocused(const Card& card, const View* liveTarget) const {
    return liveTarget != nullptr && card.view == liveTarget && (m_spread || &card != m_dragCard);
  }

  std::array<float, 4> Overview::cardBorderColor(const Card& card, const View* liveTarget) const {
    const auto& border = card.view != nullptr ? card.view->borderColors() : config().colors.border;
    if (cardIsFocused(card, liveTarget)) {
      return border.focused;
    }
    const Workspace* workspace = card.view != nullptr ? card.view->workspace() : nullptr;
    if (m_spread || workspace == nullptr || workspace->focusedView() != card.view || &card == m_dragCard) {
      return border.unfocused;
    }
    // Other rows mark where focus would land with a weaker mix.
    return mixColor(border.unfocused, border.focused, kLandingTargetBlend);
  }

  void Overview::applyProgress() {
    if (m_spread) {
      if (m_spreadLayoutDirty) {
        refreshSpreadLayout();
      }
      m_spreadZoomPixels = 0;
      m_spreadReflowPixels = 0;
    }
    if (m_shortcutsDirty) {
      m_shortcutsDirty = false;
      updateShortcutAssignments();
    }
    {
      const SceneUpdateBatch batch(m_server->scene());
      for (const auto& state : m_outputs) {
        layoutOutput(*state);
      }
      // Only a complete layout can establish a no-op, including for non-spring curves.
      if (m_spread && m_spreadReflow.animating() && m_spreadReflowPixels == 0.0) {
        m_spreadReflow.snap(1.0);
      }
      // Pinned windows get no card: the real ones fade over the filmstrip instead of blinking at either end.
      const float chrome = desktopChromeAlpha();
      applyPinnedOpacity(m_spread ? 1.0F : chrome);
      m_server->sceneRoots().setEnabled(SceneRoot::Pinned, !m_spread && chrome > 0.0F);
      // Hiding the root hides its windows without a suspension sync.
      m_server->armBackgroundFrameTimer();
    }
    scheduleFrames();
  }

  void Overview::scheduleFrames() const {
    for (const auto& state : m_outputs) {
      wlr_output_schedule_frame(state->output->wlr());
    }
  }

  // -: workspace backgrounds

  Overview::WorkspaceBackground Overview::createWorkspaceBackground(OutputState& state) const {
    WorkspaceBackground background{};
    background.tree = wlr_scene_tree_create(state.tree);
    if (background.tree == nullptr) {
      return background;
    }
    // Rows stay below every card even when created after the overview scene was populated, and above the spread's
    // strip, which they cover as the wallpaper grows back to the desktop.
    wlr_scene_node_place_above(
        &background.tree->node, state.strip != nullptr ? &state.strip->node : &state.backgroundTint->node
    );
    if (config().appearance.shadow.enabled) {
      const float clear[4] = {};
      background.shadow = wlr_scene_shadow_create(background.tree, 0, 0, 0, 0.0F, clear);
    }
    background.content = wlr_scene_tree_create(background.tree);
    if (background.content == nullptr) {
      wlr_scene_node_destroy(&background.tree->node);
      return {};
    }
    const std::array<float, 4> color = tint(config().colors.overview.workspaceBackground, m_progress);
    background.fill = wlr_scene_rect_create(background.content, 1, 1, color.data());
    createRowMirrors(state, background);
    return background;
  }

  // -: cards

  void Overview::onCardSurfaceCommit(void* data) {
    auto* entry = static_cast<CardSurface*>(data);
    Card* card = entry->card;
    Overview* self = card->overview;
    if (self->switching()) {
      const SceneUpdateBatch batch(self->m_server->scene());
      syncCardSurfaces(card);
      for (const auto& tile : self->m_switcher->tiles) {
        if (tile && &tile->card == card) {
          self->layoutSwitchPreview(*tile);
          break;
        }
      }
      return;
    }
    if (!self->m_active || card->owner == nullptr) {
      return;
    }
    // The source scene surface reconfigures on every commit. Refresh the
    // passive buffer mirrors, then re-derive their overview crop and scale.
    const SceneUpdateBatch batch(self->m_server->scene());
    syncCardSurfaces(card);
    PreviewMetrics metrics{};
    if (previewMetrics(*card->owner, *self->m_server, self->zoom(), metrics)) {
      const View* liveTarget = self->liveTargetView();
      self->layoutCard(*card, metrics, card->owner->rowScroll.current(), liveTarget);
      if (self->m_spread) {
        self->layoutCardMini(*card, liveTarget);
        self->scheduleFrames();
      } else {
        wlr_output_schedule_frame(card->owner->output->wlr());
      }
    }
  }

  Overview::Card* Overview::createCard(OutputState& state, View* view, size_t workspaceIndex) {
    // An attached dialog shows over its parent's card instead of on one of its own.
    if (view == nullptr || !view->mapped() || (view->pinned() && !m_spread) || view->attached()) {
      return nullptr;
    }
    wlr_surface* surface = view->rootSurface();
    if (surface == nullptr) {
      return nullptr;
    }
    auto card = std::make_unique<Card>();
    card->overview = this;
    card->owner = &state;
    card->view = view;
    card->workspaceIndex = workspaceIndex;
    card->tree = wlr_scene_tree_create(cardParent(state));
    if (card->tree == nullptr) {
      return nullptr;
    }
    if (m_spread) {
      card->spread.clipTree = card->tree;
      card->tree = wlr_scene_tree_create(card->spread.clipTree);
      if (card->tree == nullptr) {
        wlr_scene_node_destroy(&card->spread.clipTree->node);
        return nullptr;
      }
    }
    card->surfaceTree = wlr_scene_tree_create(card->tree);
    (void)umbrielfx_scene_node_share_capture_policy(&card->tree->node, &view->sceneTree()->node);
    if (card->surfaceTree == nullptr) {
      wlr_scene_node_destroy(&card->root()->node);
      return nullptr;
    }
    if (state.stripMinis != nullptr) {
      card->miniTree = wlr_scene_tree_create(state.stripMinis);
      if (card->miniTree != nullptr) {
        card->miniContent = wlr_scene_tree_create(card->miniTree);
        (void)umbrielfx_scene_node_share_capture_policy(&card->miniTree->node, &view->sceneTree()->node);
        wlr_scene_node_set_enabled(&card->miniTree->node, false);
      }
    }
    const std::array<float, 4> innerColor = tint(view->borderColors().unfocused, 1.0);
    const std::array<float, 4> outerColor = tint(view->borderColors().outer, 1.0);
    card->border = wlr_scene_border_create(card->tree, innerColor.data(), outerColor.data());
    if (card->border == nullptr) {
      wlr_scene_node_destroy(&card->root()->node);
      return nullptr;
    }
    wlr_scene_border_set_continuous_sampling(card->border, true);
    Card* raw = card.get();
    state.cards.push_back(std::move(card));
    m_shortcutsDirty = true;
    m_spreadLayoutDirty = true;

    forEachCardSurface(raw, addCardSurface);

    // Animation schedules the first output frame. The passive card buffers then
    // pace clients from frames where their content was actually sampled.
    m_server->scheduleSuspensionSync();
    return raw;
  }

  void Overview::restackCards(OutputState& state) {
    // Cards stack by (row, isFloatingOrFullscreen, isFocusedTile, stackingRank)
    // in both the scene and the hit-testing order so focused tiled cards keep
    // their borders intact over adjacent tiles.
    const WorkspaceGroup* group = state.output->workspaceGroup();
    if (group == nullptr) {
      return;
    }
    std::vector<View*> order;
    for (size_t row = 0; row < group->workspaceCount(); ++row) {
      if (const Workspace* workspace = group->workspaceAt(row); workspace != nullptr) {
        std::ranges::copy(workspace->stackingOrder(), std::back_inserter(order));
      }
    }
    const View* liveTarget = liveTargetView();
    const auto rank = [&order, this, liveTarget](const std::unique_ptr<Card>& card) {
      const auto it = std::ranges::find(order, card->view);
      const ptrdiff_t stackingRank = it - order.begin();
      const Workspace* workspace = card->view != nullptr ? card->view->workspace() : nullptr;
      const size_t row = workspace != nullptr ? workspace->index() : std::numeric_limits<size_t>::max();
      const bool isFloatingOrFullscreen =
          card->view != nullptr && (!card->view->tiled() || card->view->currentFullscreen());
      const bool isFocusedTile = !isFloatingOrFullscreen
          && card->view != nullptr
          && (cardIsFocused(*card, liveTarget)
              || (!m_spread
                  && card.get() != m_dragCard
                  && workspace != nullptr
                  && workspace->focusedView() == card->view));
      return std::tuple{row, isFloatingOrFullscreen, isFocusedTile, stackingRank};
    };
    if (std::ranges::is_sorted(state.cards, {}, rank)) {
      return;
    }
    // A dragged card sits in the overview root. The others restack upward from the lowest one's slot, so nodes kept
    // below the cards stay below them.
    wlr_scene_tree* parent = cardParent(state);
    const auto stacked = [parent](const std::unique_ptr<Card>& card) { return card->root()->node.parent == parent; };
    const auto lowest = std::ranges::find_if(state.cards, stacked);
    if (lowest == state.cards.end()) {
      return;
    }
    wlr_scene_node* anchor = &(*lowest)->root()->node;
    std::ranges::stable_sort(state.cards, {}, rank);
    wlr_scene_node* previous = nullptr;
    for (const auto& card : state.cards | std::views::filter(stacked)) {
      wlr_scene_node* node = &card->root()->node;
      if (previous != nullptr) {
        wlr_scene_node_place_above(node, previous);
      } else if (node != anchor) {
        wlr_scene_node_place_below(node, anchor);
      }
      previous = node;
    }
    // Miniatures stack the same way; their tree holds nothing else.
    for (const auto& card : state.cards) {
      if (card->miniTree != nullptr) {
        wlr_scene_node_raise_to_top(&card->miniTree->node);
      }
    }
  }

  void Overview::snapshotCardForClose(Card& card) {
    if (card.tree == nullptr || card.owner == nullptr || card.owner->output == nullptr || card.view == nullptr) {
      return;
    }

    auto close = card.view->windowsOutAnimation();
    if (!close) {
      return;
    }

    close->overviewCard = true;

    // Takes the card's place in the stack, so a closing tile fades under the floating cards as the live one sat.
    wlr_scene_tree* snapshot = wlr_scene_tree_create(card.tree->node.parent);
    if (snapshot == nullptr) {
      return;
    }
    wlr_scene_node_place_above(&snapshot->node, &card.tree->node);
    if (!umbrielfx_scene_node_share_capture_policy(&snapshot->node, &card.tree->node)) {
      wlr_scene_node_destroy(&snapshot->node);
      return;
    }
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_server->outputLayout(), card.owner->output->wlr(), &outputBox);
    if (outputBox.width > 0 && outputBox.height > 0) {
      wlr_scene_tree_set_clip(snapshot, &outputBox);
    }

    // Keep the output clip fixed while the copied local geometry inherits the card's presentation.
    wlr_scene_tree* presentation = wlr_scene_tree_create(snapshot);
    if (presentation == nullptr) {
      wlr_scene_node_destroy(&snapshot->node);
      return;
    }
    wlr_scene_node_set_position(&presentation->node, card.tree->node.x, card.tree->node.y);
    if (!wlr_scene_node_copy_fractional_transform_for_snapshot(&presentation->node, &card.tree->node)) {
      wlr_scene_node_destroy(&snapshot->node);
      return;
    }

    // The copied surfaces keep the card's window and overlay slots, with time frozen, on a tree of their own.
    wlr_scene_tree* surfaces = wlr_scene_tree_create(presentation);
    if (surfaces == nullptr) {
      wlr_scene_node_destroy(&snapshot->node);
      return;
    }
    wlr_scene_node_set_position(&surfaces->node, card.surfaceTree->node.x, card.surfaceTree->node.y);
    int buffersCopied = 0;
    for (const auto& entry : card.surfaces) {
      wlr_scene_buffer* source = entry->buffer;
      if (source == nullptr || source->buffer == nullptr || !source->node.enabled) {
        continue;
      }
      wlr_scene_buffer* copy = wlr_scene_buffer_create(surfaces, source->buffer);
      if (copy == nullptr) {
        continue;
      }
      wlr_scene_node_set_position(&copy->node, source->node.x, source->node.y);
      if (source->dst_width > 0 && source->dst_height > 0) {
        wlr_scene_buffer_set_dest_size(copy, source->dst_width, source->dst_height);
      }
      if (source->src_box.width > 0 && source->src_box.height > 0) {
        wlr_scene_buffer_set_source_box(copy, &source->src_box);
      }
      wlr_scene_buffer_set_transform(copy, source->transform);
      wlr_scene_buffer_set_corner_radii(copy, source->corners);
      wlr_scene_buffer_set_corner_box(copy, &source->corner_box);
      wlr_scene_buffer_set_opacity(copy, source->opacity);
      wlr_scene_node_set_clip_region(&copy->node, wlr_scene_node_get_clip_region(&source->node));
      wlr_scene_buffer_copy_color(copy, source);
      if (ColorManager* colorManager = m_server->colorManager()) {
        colorManager->applySurfaceDescriptionToBuffer(entry->surface, copy);
      }
      wlr_scene_buffer_set_filter_mode(copy, WLR_SCALE_FILTER_BILINEAR);
      wlr_scene_buffer_set_continuous_sampling(copy, true);
      wlr_scene_buffer_set_sampling_reference_size(
          copy, source->sampling_reference_width, source->sampling_reference_height
      );
      ++buffersCopied;
    }
    if (buffersCopied == 0) {
      wlr_scene_node_destroy(&surfaces->node);
    } else {
      if (card.shade != nullptr && card.shade->node.enabled) {
        wlr_scene_rect* shade = nullptr;
        updateCardShade(
            surfaces, shade, card.shade->width, card.shade->height, card.shade->corners, card.shade->color[3]
        );
      }
      if (card.view->effects().needsSurface()) {
        wlr_scene_node_copy_animations_for_snapshot(&surfaces->node, &card.surfaceTree->node);
      }
    }

    if (const auto* frame = dynamic_cast<const SsdFrame*>(card.frame.get())) {
      if (auto* chrome = wlr_scene_tree_create(presentation)) {
        frame->snapshot(chrome);
      }
    }
    std::vector<BorderSnapshot> borders;
    if (card.border != nullptr && card.border->node.enabled) {
      snapshotBorder(
          presentation, *card.border, card.border->node.x, card.border->node.y, &card.border->node,
          {
              .innerColor = cardBorderColor(card, liveTargetView()),
              .outerColor = card.view->borderColors().outer,
              .innerWidth = card.view->decorationBorderWidth(),
              .outerWidth = card.view->decorationOuterBorderWidth(),
              .cornerRadius = card.view->decorationCornerRadius(),
              .padding = card.borderPadding,
          },
          card.view->presentedOpacity(), borders
      );
    }

    if (buffersCopied == 0 && borders.empty()) {
      wlr_scene_node_destroy(&snapshot->node);
      return;
    }
    wlr_scene_node_copy_animations_for_snapshot(&snapshot->node, &card.tree->node);
    // The frozen card owns its captured geometry and windows_out lifecycle. Retain an interrupted windows_in effect,
    // but do not carry the live card's windows_move effect into the close snapshot.
    wlr_scene_node_set_animation(&snapshot->node, static_cast<unsigned>(AnimationEvent::WindowsMove), nullptr, nullptr);
    if (const CloseSnapshotId id = m_server->animateCloseSnapshot(
            card.owner->output, snapshot, presentation, std::move(borders), card.box, std::move(*close)
        );
        id != kInvalidCloseSnapshot && snapshot->node.parent == card.owner->tree) {
      std::erase_if(card.owner->closeSnapshots, [this](CloseSnapshotId held) {
        return !m_server->closeSnapshotAlive(held);
      });
      card.owner->closeSnapshots.push_back(id);
    }
    wlr_output_schedule_frame(card.owner->output->wlr());
  }

  void Overview::destroyStateTree(OutputState& state) {
    if (state.tree == nullptr) {
      return;
    }
    // A snapshot the server already reaped is skipped by id.
    for (const CloseSnapshotId id : state.closeSnapshots) {
      m_server->reparentCloseSnapshot(id, m_tree);
    }
    state.closeSnapshots.clear();
    wlr_scene_node_destroy(&state.tree->node);
    state.tree = nullptr;
  }

  void Overview::destroyCard(Card* card) {
    std::erase(m_spreadOrder, card);
    if (m_spreadSelected == card->view) {
      m_spreadSelected = nullptr;
    }
    m_spreadLayoutDirty = true;
    if (m_closePressView == card->view) {
      m_closePressView = nullptr;
    }
    if (m_closeHoverView == card->view) {
      m_closeHoverView = nullptr;
      m_server->cursor()->refreshInteractiveCursor();
    }
    // A card rebuilt under a held press (the window pinned mid-press) must not leave the press or drag behind.
    if (m_pressCard == card) {
      m_pressCard = nullptr;
    }
    if (m_spreadDragCard == card) {
      m_spreadDragCard = nullptr;
      m_server->cursor()->refreshInteractiveCursor();
    }
    const auto* frame = dynamic_cast<const SsdFrame*>(card->frame.get());
    card->view->effects().detachNodes(
        card->surfaceTree != nullptr ? &card->surfaceTree->node : nullptr,
        card->border != nullptr ? &card->border->node : nullptr,
        card->blur.node() != nullptr ? &card->blur.node()->node : nullptr,
        frame != nullptr && frame->blurNode() != nullptr ? &frame->blurNode()->node : nullptr
    );
    // Each entry's mirror destroys its copy with it.
    card->surfaces.clear();
    if (card->miniTree != nullptr) {
      wlr_scene_node_destroy(&card->miniTree->node);
      card->miniTree = nullptr;
      card->miniContent = nullptr;
    }
    // The chrome copy's nodes hang under the card tree, so it goes before the tree does.
    card->chrome.reset();
    card->frame.reset();
    destroyCardShadow(*card);
    if (card->tree != nullptr) {
      wlr_scene_node_destroy(&card->root()->node);
      card->spread.clipTree = nullptr;
      card->tree = nullptr;
      card->surfaceTree = nullptr;
    }
    card->border = nullptr;
    m_server->scheduleSuspensionSync();
  }

  void Overview::dropCard(View* view) {
    for (const auto& state : m_outputs) {
      const auto it =
          std::ranges::find_if(state->cards, [view](const std::unique_ptr<Card>& card) { return card->view == view; });
      if (it == state->cards.end()) {
        continue;
      }
      destroyCard(it->get());
      state->cards.erase(it);
      m_shortcutsDirty = true;
      return;
    }
  }

  void Overview::rebuildCard(View* view) {
    dropCard(view);
    Workspace* workspace = view->workspace();
    if (workspace == nullptr || !view->mapped()) {
      return;
    }
    OutputState* state = stateForWorkspace(workspace);
    if (state == nullptr) {
      return;
    }
    createCard(*state, view, workspace->index());
    restackCards(*state);
    layoutOutput(*state);
    wlr_output_schedule_frame(state->output->wlr());
  }

  Overview::OutputState* Overview::stateFor(const Output* output) {
    const auto it = std::ranges::find_if(m_outputs, [output](const std::unique_ptr<OutputState>& state) {
      return state->output == output;
    });
    return it == m_outputs.end() ? nullptr : it->get();
  }

  Overview::OutputState* Overview::stateForWorkspace(const Workspace* workspace) {
    if (workspace == nullptr || workspace->group() == nullptr) {
      return nullptr;
    }
    return stateFor(workspace->group()->output());
  }

  Overview::Card* Overview::findCard(const View* view) {
    for (const auto& state : m_outputs) {
      for (const auto& card : state->cards) {
        if (card->view == view) {
          return card.get();
        }
      }
    }
    return nullptr;
  }

  bool Overview::presentsLive(const View* view) const {
    if (switching()) {
      return config().overview.switcher.style != SwitcherStyle::Icons
          && std::ranges::any_of(m_switcher->tiles, [view](const auto& tile) {
               return tile->card.view == view->placementRoot();
             });
    }
    if (!m_active || (view->presentationSuppressed() && !m_spread)) {
      return false;
    }
    return std::ranges::any_of(m_outputs, [view](const auto& state) {
      return std::ranges::any_of(state->cards, [view](const auto& card) { return card->view == view; });
    });
  }

  void Overview::renderCardShortcut(Card& card) {
    if (card.badge != nullptr) {
      wlr_scene_node_destroy(&card.badge->node);
    }
    card.badge = nullptr;
    card.badgeRect = nullptr;
    card.badgeText = nullptr;
    card.badgeWidth = 0;
    card.badgeHeight = 0;

    if (card.shortcut.empty() || card.tree == nullptr || card.owner == nullptr || card.owner->output == nullptr) {
      return;
    }

    const Output* output = cardOutput(card);
    const double scale = std::max(1.0, std::ceil(static_cast<double>(output->wlr()->scale)));
    const size_t matched = card.shortcutMatched == SIZE_MAX ? 0 : std::min(card.shortcutMatched, card.shortcut.size());
    const std::string_view shortcut(card.shortcut);
    const auto& colors = config().colors;
    const std::array<float, 4>& badgeColor = colors.overview.badge;
    card.badgeBackground = keycapBackgroundColor(colors.background, badgeColor);
    const std::string markup = std::format(
        "<span foreground='{}' weight='bold'>{}</span><span foreground='{}' weight='bold'>{}</span>",
        rgbaHex(colors.textPrimary), escapeMarkup(shortcut.substr(0, matched)), rgbaHex(badgeColor),
        escapeMarkup(shortcut.substr(matched))
    );
    TextBufferResult rendered = renderTextBuffer({
        .markup = markup,
        .font = "monospace 19",
        .maxWidth = 350,
        .padding = 0,
        .scale = scale,
        .bgA = 0.0,
    });
    if (rendered.buffer == nullptr) {
      return;
    }

    card.badge = wlr_scene_tree_create(card.tree);
    if (card.badge == nullptr) {
      wlr_buffer_drop(rendered.buffer);
      return;
    }
    // Keycap proportions: the label's line box sets the height, and the badge is
    // never narrower than it is tall, so a single character reads as a square.
    constexpr int kBadgeSidePad = 8;
    const int badgeHeight = rendered.logicalHeight;
    const int badgeWidth = std::max(rendered.logicalWidth + 2 * kBadgeSidePad, badgeHeight);
    const std::array<float, 4> background = tint(card.badgeBackground, 1.0);
    card.badgeRect = wlr_scene_rect_create(card.badge, badgeWidth, badgeHeight, background.data());
    card.badgeText = wlr_scene_buffer_create(card.badge, rendered.buffer);
    wlr_buffer_drop(rendered.buffer);
    if (card.badgeRect == nullptr || card.badgeText == nullptr) {
      wlr_scene_node_destroy(&card.badge->node);
      card.badge = nullptr;
      card.badgeRect = nullptr;
      card.badgeText = nullptr;
      return;
    }

    wlr_scene_node_set_position(
        &card.badgeText->node, (badgeWidth - rendered.logicalWidth) / 2, (badgeHeight - rendered.logicalHeight) / 2
    );
    wlr_scene_buffer_set_dest_size(card.badgeText, rendered.logicalWidth, rendered.logicalHeight);
    card.badgeText->point_accepts_input = rejectInput;
    card.badgeWidth = badgeWidth;
    card.badgeHeight = badgeHeight;
    wlr_scene_node_raise_to_top(&card.badge->node);
    wlr_scene_node_set_enabled(&card.badge->node, false);
  }

  void Overview::assignShortcuts() {
    m_shortcutInput.clear();
    m_shortcutsDirty = true;
    if (m_spread && !m_closing) {
      m_spreadLayoutDirty = true;
    }
    applyProgress();
  }

  void Overview::updateShortcutAssignments() {
    const auto updateCard = [this](Card& card, std::string label) {
      const bool changed = card.shortcut != label;
      card.shortcut = std::move(label);
      card.shortcutMatched = 0;
      if (changed) {
        renderCardShortcut(card);
      }
    };
    const auto clearAll = [&] {
      for (const auto& state : m_outputs) {
        for (const auto& card : state->cards) {
          updateCard(*card, {});
        }
      }
    };

    if (!m_active || m_closing || !config().overview.shortcuts || config().overview.shortcutKeys.size() < 2) {
      clearAll();
      return;
    }

    std::vector<OutputState*> orderedStates;
    orderedStates.reserve(m_outputs.size());
    Output* preferred = m_server->outputFromWlr(m_server->preferredOutput());
    if (OutputState* state = stateFor(preferred)) {
      orderedStates.push_back(state);
    }
    for (const auto& state : m_outputs) {
      if (orderedStates.empty() || state.get() != orderedStates.front()) {
        orderedStates.push_back(state.get());
      }
    }

    const double z = std::clamp(config().overview.zoom, 0.1, 0.75);
    std::vector<Card*> eligible;
    for (OutputState* state : orderedStates) {
      PreviewMetrics metrics{};
      if (state == nullptr || !previewMetrics(*state, *m_server, z, metrics)) {
        continue;
      }
      WorkspaceGroup* group = state->output->workspaceGroup();
      if (group == nullptr) {
        continue;
      }

      std::vector<size_t> visible;
      visible.reserve(group->workspaceCount());
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        const wlr_box preview = previewBox(metrics, state->rowScroll.target(), index);
        wlr_box shown{};
        if (wlr_box_intersection(&shown, &preview, &metrics.outputBox)) {
          visible.push_back(index);
        }
      }
      std::ranges::stable_sort(visible, [state](size_t left, size_t right) {
        const double leftDistance = std::abs(static_cast<double>(left) - state->rowScroll.target());
        const double rightDistance = std::abs(static_cast<double>(right) - state->rowScroll.target());
        return leftDistance == rightDistance ? left < right : leftDistance < rightDistance;
      });

      struct PositionedCard {
        Card* card = nullptr;
        int x = 0;
        int y = 0;
      };
      // Traverse along the scrolling axis first: it is the axis cards are laid out on.
      const bool horizontalWorkspaces = metrics.axis == WorkspaceAxis::Horizontal;
      for (const size_t index : visible) {
        const wlr_box preview = previewBox(metrics, state->rowScroll.target(), index);
        std::vector<PositionedCard> previewCards;
        for (const auto& card : state->cards) {
          if (card->workspaceIndex != index
              || card->view == nullptr
              || !card->view->mapped()
              || card->view->tabHidden()
              || card->view->layoutCovered()) {
            continue;
          }
          const int x =
              preview.x + static_cast<int>(std::lround((card->view->layoutTargetX() - metrics.outputBox.x) * z));
          const int y =
              preview.y + static_cast<int>(std::lround((card->view->layoutTargetY() - metrics.outputBox.y) * z));
          previewCards.push_back({.card = card.get(), .x = x, .y = y});
        }
        std::ranges::stable_sort(
            previewCards, [horizontalWorkspaces](const PositionedCard& left, const PositionedCard& right) {
              if (horizontalWorkspaces) {
                return left.y == right.y ? left.x < right.x : left.y < right.y;
              }
              return left.x == right.x ? left.y < right.y : left.x < right.x;
            }
        );
        for (const PositionedCard& positioned : previewCards) {
          eligible.push_back(positioned.card);
        }
      }
    }

    if (m_spread) {
      eligible = m_spreadOrder;
    }
    const auto assignmentFor = [this](const View* view) -> ShortcutAssignment* {
      const auto assignment = std::ranges::find_if(m_shortcutAssignments, [view](const ShortcutAssignment& item) {
        return item.view == view;
      });
      return assignment == m_shortcutAssignments.end() ? nullptr : &*assignment;
    };
    for (Card* card : eligible) {
      if (assignmentFor(card->view) == nullptr) {
        m_shortcutAssignments.push_back({.view = card->view, .label = {}});
      }
    }

    m_shortcutLabelCapacity = std::max(m_shortcutLabelCapacity, m_shortcutAssignments.size());
    const std::vector<std::string> labels = shortcutLabels(m_shortcutLabelCapacity, config().overview.shortcutKeys);
    std::vector<bool> used(labels.size(), false);
    const auto labelIndex = [&labels](std::string_view label) {
      for (size_t index = 0; index < labels.size(); ++index) {
        if (labels[index] == label) {
          return index;
        }
      }
      return labels.size();
    };

    for (ShortcutAssignment& assignment : m_shortcutAssignments) {
      const size_t index = labelIndex(assignment.label);
      if (index == labels.size() || used[index]) {
        assignment.label.clear();
      } else {
        used[index] = true;
      }
    }
    size_t nextUnused = 0;
    for (ShortcutAssignment& assignment : m_shortcutAssignments) {
      if (!assignment.label.empty()) {
        continue;
      }
      while (nextUnused < used.size() && used[nextUnused]) {
        ++nextUnused;
      }
      if (nextUnused == labels.size()) {
        break;
      }
      assignment.label = labels[nextUnused];
      used[nextUnused] = true;
    }

    for (Card* card : eligible) {
      ShortcutAssignment* assignment = assignmentFor(card->view);
      updateCard(*card, assignment != nullptr ? assignment->label : std::string{});
    }
    for (const auto& state : m_outputs) {
      for (const auto& card : state->cards) {
        if (std::ranges::find(eligible, card.get()) == eligible.end()) {
          updateCard(*card, {});
        }
      }
    }
  }

  void Overview::populateCards(OutputState& state) {
    WorkspaceGroup* group = state.output->workspaceGroup();
    if (group == nullptr) {
      return;
    }
    for (size_t row = 0; row < group->workspaceCount(); ++row) {
      Workspace* workspace = group->workspaceAt(row);
      if (workspace == nullptr) {
        continue;
      }
      // Created bottom to top in window stacking order; restackCards then sorts
      // by (row, isFloatingOrFullscreen, isFocusedTile, stackingRank).
      for (View* view : workspace->stackingOrder()) {
        if (view != nullptr && view->mapped() && (!view->pinned() || m_spread)) {
          createCard(state, view, row);
        }
      }
    }
    restackCards(state);
  }

  void Overview::buildState() {
    UMBRIEL_ZONE("Overview::buildState");
    m_tree = m_server->sceneRoots().tree(SceneRoot::Overview);
    if (m_spread) {
      m_spreadTree = wlr_scene_tree_create(m_tree);
      if (m_spreadTree == nullptr) {
        return;
      }
    }
    for (const auto& output : m_server->outputs()) {
      WorkspaceGroup* group = output->workspaceGroup();
      if (group == nullptr || group->workspaceCount() == 0 || !output->wlr()->enabled) {
        continue;
      }
      auto state = std::make_unique<OutputState>();
      state->output = output.get();
      state->tree = wlr_scene_tree_create(m_tree);
      if (state->tree == nullptr) {
        continue;
      }
      if (config().overview.backgroundBlur && config().appearance.blur.enabled) {
        state->backgroundBlur = wlr_scene_blur_create(m_server->sceneRoots().tree(SceneRoot::OverviewBlur), 1, 1);
        if (state->backgroundBlur != nullptr) {
          wlr_scene_blur_set_should_only_blur_bottom_layer(state->backgroundBlur, config().appearance.blur.optimized);
        }
      }
      const std::array<float, 4> backgroundTint = tint(config().colors.overview.backgroundTint, 0.0);
      state->backgroundTint = wlr_scene_rect_create(state->tree, 1, 1, backgroundTint.data());
      wlr_scene_rect_set_corner_radius(state->backgroundTint, 0);
      if (m_spread && config().overview.spread.workspaceStrip) {
        state->strip = wlr_scene_tree_create(state->tree);
        state->stripMinis = state->strip != nullptr ? wlr_scene_tree_create(state->strip) : nullptr;
      }
      state->workspaceBackgrounds.reserve(group->workspaceCount());
      for (size_t row = 0; row < group->workspaceCount(); ++row) {
        state->workspaceBackgrounds.push_back(createWorkspaceBackground(*state));
      }
      state->tileShadows = wlr_scene_tree_create(state->tree);
      state->activeWorkspaceIndex = group->active() != nullptr ? group->active()->index() : 0;
      state->rowScroll.snap(static_cast<double>(state->activeWorkspaceIndex));
      OutputState* raw = state.get();
      m_outputs.push_back(std::move(state));
      populateCards(*raw);
    }
    if (m_spreadTree != nullptr) {
      // One unclipped tree for cards from every monitor; backgrounds stay clipped to their own outputs.
      wlr_scene_node_raise_to_top(&m_spreadTree->node);
    }
  }

  // -: open/close

  bool Overview::beginPresentation() {
    UMBRIEL_ZONE("Overview::beginPresentation");
    if (m_active) {
      return true;
    }
    if (m_server->sessionLocked()) {
      return false;
    }
    // A data-device drag owns wlroots' pointer and keyboard grabs until the initiating button is released. Taking
    // overview input ownership now would hide that release from the drag and leave both grabs active.
    if (m_server->seat()->wlr()->drag != nullptr) {
      kLog.debug("overview open ignored during active client drag");
      return false;
    }
    m_server->cursor()->resetMode();
    // An in-flight three-finger switch settles on the filmstrip instead of the hidden desktop slide.
    const Gestures::SwitchPick switchPick = m_server->gestures()->pickSwitchForOverview();
    for (const auto& output : m_server->outputs()) {
      WorkspaceGroup* group = output->workspaceGroup();
      if (group == nullptr) {
        continue;
      }
      group->slideFinish();
      // Settle the visual scroll onto the layout scroll so cards at progress 0
      // sit exactly where the real windows are.
      if (Workspace* workspace = group->active()) {
        workspace->arrange(false);
      }
    }
    // Before buildState: reconcileDynamic must not invalidate cards mid-build.
    if (switchPick.group != nullptr) {
      switchPick.group->activate(switchPick.target, false);
    }

    buildState();
    if (m_outputs.empty()) {
      teardown();
      return false;
    }
    m_server->cursor()->resetWheelAccumulation();

    if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
      // The pads fade out over the opening overview instead of vanishing under it.
      scratchpad->hideAll();
      m_server->sceneRoots().liftScratchpadsAboveOverview();
    }

    m_active = true;
    // Cards need their home trees now, so land deferred release re-homes here
    // instead of waiting for the tick.
    const auto overviewViews = m_server->registry().all();
    for (const auto& entry : overviewViews) {
      if (View* v = entry.get(); v != nullptr) {
        v->flushReleaseRehome();
      }
    }
    m_closing = false;
    m_progress = 0.0;
    m_targetProgress = 0.0;
    m_pendingFocus = nullptr;
    m_pointerOutput = m_server->outputFromWlr(m_server->preferredOutput());
    if (m_spread) {
      m_spreadOutput = m_pointerOutput != nullptr ? m_pointerOutput : m_outputs.front()->output;
      if (Workspace* workspace = preferredWorkspace()) {
        m_spreadSelected = workspace->focusedView();
      }
    }
    m_server->notifyOverviewChanged();

    // Initialize every View's canonical presentation box before cards consume it. Hidden workspaces normally skip
    // scene presentation entirely, but while overview is active their hidden nodes carry the same position and size
    // state that would be shown if the workspace were active.
    for (const auto& output : m_server->outputs()) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          if (Workspace* workspace = group->workspaceAt(index)) {
            workspace->arrange(false);
          }
        }
      }
    }
    if (switchPick.group != nullptr) {
      if (OutputState* state = stateFor(switchPick.group->output())) {
        // Read the row after activate: reconcileDynamic may have dropped the workspace the swipe left.
        const auto row = static_cast<double>(switchPick.target->index());
        state->rowScroll.snap(row + switchPick.offset);
        animateRow(*state, row, switchPick.velocity);
      }
    }
    assignShortcuts();

    m_server->sceneRoots().setEnabled(SceneRoot::Windows, false);
    m_server->sceneRoots().setEnabled(SceneRoot::Fullscreen, false);
    wlr_scene_node_set_enabled(&m_tree->node, true);
    // Bottom-layer surfaces are mirrored into every row, so the real ones step aside the way windows do. The
    // background layer stays: it is the blur source and what shows around the filmstrip.
    if (config().overview.workspaceWallpaper && !m_spread) {
      m_server->sceneRoots().setEnabled(SceneRoot::ShellBottom, false);
    }

    m_server->focus().clearKeyboardFocus();
    activateLiveTarget();
    m_server->cursor()->clearPointerFocus();
    m_server->cursor()->clearConstraint();
    m_server->cursor()->refreshInteractiveCursor();

    applyProgress();
    m_server->sceneRoots().setEnabled(SceneRoot::OverviewBlur, true);
    for (const auto& state : m_outputs) {
      state->output->markBlurBackgroundDirty();
    }
    kLog.debug("overview opened on {} output(s)", m_outputs.size());
    return true;
  }

  void Overview::open(bool spread) {
    UMBRIEL_ZONE("Overview::open");
    cancelSwitcher();
    if (m_active && m_spread != spread) {
      forceClose();
    }
    if (m_active) {
      if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
        scratchpad->hideAll();
        m_server->sceneRoots().liftScratchpadsAboveOverview();
      }
      m_closing = false;
      m_server->notifyOverviewChanged();
      m_pendingFocus = nullptr;
      if (m_progress < 1.0 || m_targetProgress < 1.0) {
        startAnimation(1.0, false);
      }
      return;
    }
    m_spread = spread;
    if (!beginPresentation()) {
      m_spread = false;
      return;
    }
    startAnimation(1.0, false);
  }

  void Overview::toggle(bool spread) {
    if (m_active && !m_closing) {
      close();
    } else {
      open(spread);
    }
  }

  void Overview::close() { dismiss(0); }

  void Overview::dismiss(double releaseVelocity) {
    if (switching()) {
      cancelSwitcher();
      return;
    }
    // The spread works like a switcher: a close that is not a cancel activates the highlighted window. One that already
    // has focus on its active workspace is restored plainly, without a column reveal or a cursor warp.
    View* target = m_spread ? m_spreadSelected : nullptr;
    if (target == nullptr || !target->mapped()) {
      beginClose(nullptr, releaseVelocity);
      return;
    }
    const Workspace* workspace = target->workspace();
    if (workspace != nullptr && workspace->active() && workspace->focusedView() == target) {
      beginClose(target, releaseVelocity);
    } else {
      closeToWorkspace(target->workspace(), target, true, releaseVelocity);
    }
  }

  void Overview::closeToWorkspace(Workspace* workspace, View* focus, bool warpCursor, double releaseVelocity) {
    if (switching()) {
      finishSwitcher(focus);
      return;
    }
    if (!m_active || m_closing) {
      return;
    }
    if (workspace != nullptr && workspace->group() != nullptr && workspace->group()->active() != workspace) {
      // No slide: the real trees are hidden, the filmstrip is the transition.
      workspace->group()->activate(workspace, false);
    }
    if (focus != nullptr && focus->mapped()) {
      // Overview focus keeps keyboard input withheld, but it updates the workspace and starts any scrolling-column
      // reveal. Begin it before the closing zoom so both animations receive their first tick together. finishAnimation
      // repeats the focus after teardown to deliver keyboard focus once the real trees own input again.
      m_server->focus().focusView(focus, FocusReason::PointerPress);
      if (focus->workspace() != nullptr && focus->workspace()->layoutConfig().scrolling.centerOnOverviewSelect) {
        focus->workspace()->centerFocusedColumn();
      }
    }
    beginClose(focus, releaseVelocity, warpCursor);
  }

  void Overview::beginClose(View* focus, double releaseVelocity, bool warpCursor) {
    if (!m_active || m_closing) {
      return;
    }
    m_server->cursor()->resetWheelAccumulation();
    // A close releases any navigation mid-gesture. Input events carry monotonic milliseconds, so the release sample
    // shares their clock and bleeds the speed of fingers that came to rest before the close.
    if (cardDragging()) {
      endDrag(false);
    } else {
      endNavigation(false, monotonicMsec(), m_navigationSource);
    }
    if (m_spreadDragCard != nullptr) {
      endSpreadDrag(nullptr);
    }
    hideDropHint();
    m_pressCard = nullptr;
    m_pressWorkspace = nullptr;
    m_pressTab = nullptr;
    m_stripPressWorkspace = nullptr;
    clearMiddlePress();
    if (std::exchange(m_closeHoverView, nullptr) != nullptr) {
      m_server->cursor()->refreshInteractiveCursor();
    }
    m_pendingFocus = focus;
    m_pendingCursorWarp = warpCursor && config().input.cursor.followsFocus && focus != nullptr;
    for (const auto& state : m_outputs) {
      const WorkspaceGroup* group = state->output->workspaceGroup();
      if (group != nullptr && group->active() != nullptr) {
        animateRow(*state, static_cast<double>(group->active()->index()));
      }
    }
    // The pointer's output decides which workspace is focused, so a window on another one counts only if the cursor
    // follows it there.
    m_server->workspaceInventory().endBrowse(m_pendingCursorWarp ? focus->workspace() : preferredWorkspace());
    startAnimation(0.0, true, releaseVelocity);
  }

  void Overview::forceClose() {
    if (switching()) {
      cancelSwitcher();
      return;
    }
    if (!m_active) {
      return;
    }
    m_zoomAnim.snap(0.0);
    for (const auto& state : m_outputs) {
      state->rowScroll.snap(state->rowScroll.current());
    }
    if (m_dragCard != nullptr) {
      endDrag(false, false);
    }
    m_pendingFocus = nullptr;
    m_server->workspaceInventory().endBrowse(preferredWorkspace());
    teardown();
    restoreFocus(nullptr);
  }

  void Overview::startAnimation(double target, bool closing, double releaseVelocity) {
    if (closing) {
      m_search.reset();
    }
    m_closing = closing;
    if (!closing) {
      m_server->workspaceInventory().beginBrowse();
    }
    m_server->notifyOverviewChanged();
    m_targetProgress = target;
    m_progressFrom = m_progress;
    // The frame's rounding margin depends on which endpoint we are approaching.
    m_spreadZoomPixels = std::numeric_limits<double>::infinity();
    const auto& animation = config().animation;
    const auto& overview = animation.overview;
    if (!animation.enabled || !overview.enabled) {
      m_zoomAnim.snap(1.0);
      m_progress = target;
      for (const auto& state : m_outputs) {
        state->rowScroll.snap(state->rowScroll.target());
      }
      finishAnimation();
      return;
    }
    m_zoomAnim.snap(0.0);
    if (overview.curve.easing == Easing::Spring) {
      // Physics mode, so the tail can end once it no longer moves a pixel. The zoom runs the span from where the
      // gesture left off to the target, so a release speed given in progress per second is that speed over this span.
      const double span = m_targetProgress - m_progressFrom;
      m_zoomAnim.settleSpring(1.0, overview.curve.spring, span != 0.0 ? releaseVelocity / span : 0.0);
    } else {
      m_zoomAnim.retarget(1.0, overview.durationMs, overview.curve);
    }
    // A gesture release hands over mid-motion. Starting the clock at the release, not at the next tick, keeps that tick
    // from repeating the last gesture frame.
    m_zoomAnim.seedStartMsec(static_cast<double>(m_server->animationClockMsec()));
    // Animations only tick from an output frame; kick one so an idle desktop starts the zoom.
    scheduleFrames();
  }

  void Overview::animateRow(OutputState& state, double target, double releaseVelocity) {
    if (m_spread) {
      state.rowScroll.snap(target);
      return;
    }
    const auto& animation = config().animation;
    const auto& overview = animation.overview;
    if (!animation.enabled || !overview.enabled) {
      state.rowScroll.snap(target);
      applyProgress();
      refreshDragTarget();
      return;
    }
    if (overview.workspaceCurve.easing == Easing::Spring) {
      state.rowScroll.settleSpring(target, overview.workspaceCurve.spring, releaseVelocity);
    } else {
      state.rowScroll.retarget(target, overview.durationMs, overview.workspaceCurve);
    }
    state.rowScroll.seedStartMsec(static_cast<double>(m_server->animationClockMsec()));
    // Animations only tick from an output frame; kick one so an idle desktop
    // starts both timelines from the same frame.
    scheduleFrames();
  }

  bool Overview::tickAnimations(double nowMsec) {
    if (switching()) {
      if (std::exchange(m_switcher->pendingLayout, false)) {
        layoutSwitcher();
      }
      if (m_switcher->motion.tick(nowMsec)) {
        m_switcher->motion.finishQuantizedSpringTail(std::ceil(m_switcher->motionPixels));
        presentSwitcher();
      }
      return m_switcher->motion.animating();
    }
    bool active = m_dropHint != nullptr && m_dropHint->tickAnimations(nowMsec);
    const bool spreadTicked = m_spreadReflow.tick(nowMsec);
    const bool zoomTicked = m_zoomAnim.tick(nowMsec);
    // Zoom and reflow share the same edges. Only use the last layout's half-pixel margin when the other
    // timeline is settled and the endpoints are still valid.
    const bool spreadStable = !m_spreadLayoutDirty && !m_cardPresentationDirty && m_spreadDragCard == nullptr;
    if (spreadTicked && spreadStable && !m_zoomAnim.animating() && m_progress == 1.0) {
      m_spreadReflow.finishQuantizedSpringTail(std::max(1.0, std::ceil(m_spreadReflowPixels)));
    }
    if (zoomTicked
        && m_zoomAnim.animating()
        && m_zoomAnim.curve().easing == Easing::Spring
        && (!m_spread || (spreadStable && !m_spreadReflow.animating()))) {
      static_cast<void>(m_zoomAnim.finishSpringTail(zoomPixelsPerUnit()));
    }
    if (zoomTicked) {
      const double value = m_zoomAnim.current();
      m_progress = m_progressFrom + (m_targetProgress - m_progressFrom) * value;
    }
    bool rowTicked = false;
    for (const auto& state : m_outputs) {
      const bool ticked = state->rowScroll.tick(nowMsec);
      if (ticked && state->rowScroll.animating() && state->rowScroll.curve().easing == Easing::Spring) {
        PreviewMetrics metrics;
        if (previewMetrics(*state, *m_server, zoom(), metrics)) {
          finishRowScrollSpringTail(*state, metrics);
        }
      }
      rowTicked = ticked || rowTicked;
      active = active || state->rowScroll.animating();
    }
    if (zoomTicked || rowTicked || spreadTicked || m_cardPresentationDirty) {
      applyProgress();
    }
    if (rowTicked || zoomTicked) {
      refreshDragTarget();
    }
    m_cardPresentationDirty = false;
    // Cards mirror their views' animation slots, whose timelines keep running after card layout settles. Persistent
    // effect clocks advance only on the card output's effect frames.
    if (m_active) {
      syncCardEffects();
    }
    for (const auto& state : m_outputs) {
      bindAnimationEffect(
          &state->tree->node, AnimationEvent::Overview, m_zoomAnim.animating() ? m_zoomAnim : state->rowScroll,
          m_closing ? -1.0F : 1.0F
      );
    }
    if (zoomTicked && !m_zoomAnim.animating()) {
      finishAnimation();
    }
    return m_zoomAnim.animating() || m_spreadReflow.animating() || active;
  }

  bool Overview::hasActiveAnimations() const {
    if (switching()) {
      return m_switcher->pendingLayout || m_switcher->motion.animating();
    }
    return m_zoomAnim.animating()
        || m_spreadReflow.animating()
        || std::ranges::any_of(m_outputs, [](const auto& state) { return state->rowScroll.animating(); })
        || (m_dropHint != nullptr && m_dropHint->hasActiveAnimations());
  }

  void Overview::finishAnimation() {
    if (!m_closing) {
      applyProgress();
      return;
    }
    View* focus = m_pendingFocus;
    const bool warpCursor = m_pendingCursorWarp;
    m_pendingFocus = nullptr;
    m_pendingCursorWarp = false;
    // The real trees stay hidden until teardown, so a workspace switch during the close runs as the row scroll. The
    // close still ends with the zoom, so binds keep their timing; a row still travelling hands its offset and velocity
    // to the real slide. beginClose retargets each row to the active workspace, so a row resting there is not carried.
    std::vector<std::tuple<WorkspaceGroup*, double, double>> carried;
    for (const auto& state : m_outputs) {
      const AnimatedValue& row = state->rowScroll;
      WorkspaceGroup* group = state->output->workspaceGroup();
      if (group != nullptr && row.animating() && row.from() != row.target()) {
        carried.emplace_back(group, std::clamp(row.current() - row.target(), -1.0, 1.0), row.velocity());
      }
    }
    teardown();
    // Real trees are visible again: settle each active workspace so window
    // positions match where the cards landed.
    for (const auto& output : m_server->outputs()) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        if (Workspace* workspace = group->active()) {
          workspace->markArrange(false);
        }
      }
    }
    for (const auto& [group, offset, velocity] : carried) {
      if (group->slideBegin(offset < 0, offset > 0)) {
        group->slideApply(offset);
        group->slideSettle(0, velocity);
      }
    }
    restoreFocus(focus);
    if (warpCursor && focus != nullptr && focus->mapped() && seatFocusedWindow(*m_server) == focus->inputDelegate()) {
      m_server->cursor()->warpToView(*focus);
    }
  }

  void Overview::restoreFocus(View* focus) {
    if (focus != nullptr && focus->mapped()) {
      m_server->focus().focusView(focus, FocusReason::PointerPress);
    } else {
      m_server->focus().refocus();
    }
    // Focus chrome changed while the windows were hidden (the live target moved during the overview, focus returned
    // during the close or just now), so they reappear with the settled result.
    for (const auto& view : m_server->registry().all()) {
      view->settleFocusChrome();
    }
  }

  void Overview::teardown() {
    m_search.reset();
    if (cardDragging()) {
      finishDragNavigation(false);
    }
    m_server->cursor()->resetWheelAccumulation();
    cancelNavigation();
    clearMiddlePress();
    hideDropHint();
    for (const auto& state : m_outputs) {
      clearDesktop(*state);
      for (const auto& card : state->cards) {
        destroyCard(card.get());
      }
      state->cards.clear();
      if (state->backgroundBlur != nullptr) {
        wlr_scene_node_destroy(&state->backgroundBlur->node);
        state->backgroundBlur = nullptr;
      }
      destroyStateTree(*state);
      state->output->markBlurBackgroundDirty();
      wlr_output_schedule_frame(state->output->wlr());
    }
    m_outputs.clear();
    if (m_spreadTree != nullptr) {
      wlr_scene_node_destroy(&m_spreadTree->node);
      m_spreadTree = nullptr;
    }
    m_spread = false;
    m_spreadOutput = nullptr;
    m_spreadSelected = nullptr;
    m_spreadOrder.clear();
    m_spreadLayoutDirty = true;
    m_spreadClosePressed = false;
    m_spreadBackgroundPressed = false;
    m_closePressView = nullptr;
    m_closeHoverView = nullptr;
    m_spreadDragCard = nullptr;
    m_stripHover = nullptr;
    m_stripPressWorkspace = nullptr;
    m_spreadReflow.snap(1.0);
    m_server->sceneRoots().setEnabled(SceneRoot::OverviewBlur, false);

    if (m_tree != nullptr) {
      wlr_scene_node_set_enabled(&m_tree->node, false);
    }
    m_server->sceneRoots().setEnabled(SceneRoot::Windows, true);
    m_server->sceneRoots().setEnabled(SceneRoot::Fullscreen, true);
    m_server->sceneRoots().setEnabled(SceneRoot::Pinned, true);
    if (m_active) {
      applyPinnedOpacity(1.0F);
    }
    m_server->sceneRoots().setEnabled(SceneRoot::ShellBottom, true);
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
      scratchpad->updateStacking();
    }

    m_active = false;
    m_closing = false;
    m_progress = 0.0;
    m_targetProgress = 0.0;
    m_pointerOutput = nullptr;
    m_server->notifyOverviewChanged();
    m_pressCard = nullptr;
    m_pressWorkspace = nullptr;
    m_pressTab = nullptr;
    m_dragCard = nullptr;
    m_dragSourceWorkspace = nullptr;
    m_dragSourceWidth.reset();
    m_dragSourceHeights = {};
    m_drop = {};
    m_dropWorkspaceGroup = nullptr;
    m_server->cursor()->refreshInteractiveCursor();
    m_cardPresentationDirty = false;
    m_gestureOpenedHere = false;
    // The focus restore that follows lands on a restored active pad.
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
        std::exchange(m_restorePads, false) && scratchpad != nullptr) {
      scratchpad->restoreHidden();
    }
    m_shortcutInput.clear();
    m_shortcutAssignments.clear();
    m_shortcutLabelCapacity = 0;
    m_server->workspaceInventory().reconcileDynamic();
    m_server->scheduleSuspensionSync();
  }

  // -: gesture

  void Overview::gestureUpdate(double progress, bool spread) {
    if (switching()) {
      return;
    }
    if (!m_active) {
      if (progress <= 0.0) {
        return;
      }
      m_spread = spread;
      if (!beginPresentation()) {
        m_spread = false;
        return;
      }
      m_gestureOpenedHere = true;
    }
    // Catching the closing overview again keeps it, so the pads stay hidden.
    m_restorePads = false;
    m_zoomAnim.snap(0.0);
    for (const auto& state : m_outputs) {
      state->rowScroll.snap(state->rowScroll.current());
    }
    m_closing = false;
    m_server->workspaceInventory().beginBrowse();
    m_server->notifyOverviewChanged();
    m_progress = progress;
    m_targetProgress = progress;
    applyProgress();
  }

  void Overview::gestureEnd(bool commitOpen, double releaseVelocity) {
    if (switching()) {
      return;
    }
    if (!m_active) {
      return;
    }
    // An opening swipe abandoned before it committed is a cancel, not a choice.
    const bool abandonedOpen = std::exchange(m_gestureOpenedHere, false);
    if (commitOpen) {
      startAnimation(1.0, false, releaseVelocity);
    } else if (abandonedOpen) {
      m_restorePads = true;
      beginClose(nullptr, releaseVelocity);
    } else {
      dismiss(releaseVelocity);
    }
  }

  // -: hooks

  void Overview::onViewMapped(View* view) {
    if (switching()) {
      refreshSwitcher();
      return;
    }
    if (!m_active || view == nullptr || !view->mapped() || (view->pinned() && !m_spread)) {
      return;
    }
    if (view->attached()) {
      onViewAttachmentsChanged(view->placementRoot());
      return;
    }
    Workspace* workspace = view->workspace();
    OutputState* state = stateForWorkspace(workspace);
    if (state == nullptr || findCard(view) != nullptr) {
      return;
    }
    if (createCard(*state, view, workspace->index()) == nullptr) {
      return;
    }
    restackCards(*state);
    assignShortcuts();
  }

  void Overview::onViewAttachmentsChanged(View* parent) {
    if (switching()) {
      refreshSwitcher();
      return;
    }
    if (!m_active || parent == nullptr) {
      return;
    }
    Card* card = findCard(parent->placementRoot());
    if (card == nullptr || card->owner == nullptr) {
      return;
    }
    // The card's own surfaces stay; the dialogs' are mirrored again from the current attachments.
    // Erasing an entry destroys its mirror and copy.
    std::erase_if(card->surfaces, [card](const std::unique_ptr<CardSurface>& entry) {
      return entry->view != card->view;
    });
    syncCardSurfaces(card);
    layoutOutput(*card->owner);
    wlr_output_schedule_frame(card->owner->output->wlr());
  }

  void Overview::onViewPinnedChanged(View* view) {
    if (switching()) {
      refreshSwitcher();
      return;
    }
    if (!m_active || view == nullptr || !view->mapped()) {
      return;
    }
    if (m_spread) {
      view->setOverviewOpacity(1.0F);
      rebuildCard(view);
      assignShortcuts();
      return;
    }
    // A pinned window shows through the overview only at the desktop chrome's alpha; a card mirrors full opacity.
    view->setOverviewOpacity(view->pinned() ? desktopChromeAlpha() : 1.0F);
    Card* card = findCard(view);
    OutputState* state = card != nullptr ? card->owner : stateForWorkspace(view->workspace());
    if (view->pinned()) {
      if (card == nullptr) {
        return;
      }
      if (m_pressCard == card) {
        m_pressCard = nullptr;
      }
      if (m_middlePressCard == card) {
        clearMiddlePress();
      }
      if (m_drop.view == view) {
        m_drop.view = nullptr;
        m_drop.edge = 0;
        hideDropHint();
      }
      if (m_dragCard == card) {
        if (!m_dragTabGroup.tabs.empty()) {
          landTabGroup(*view, std::exchange(m_dragTabGroup, {}), /*closing=*/false);
        }
        hideDropHint();
        finishDragNavigation(false);
        m_dragCard = nullptr;
        settleRowsOnActiveWorkspace();
        m_dragSourceWorkspace = nullptr;
        m_dragSourceWidth.reset();
        m_dragSourceHeights = {};
        m_drop = {};
        m_dropWorkspaceGroup = nullptr;
        m_server->cursor()->refreshInteractiveCursor();
      }
      std::erase_if(m_shortcutAssignments, [view](const ShortcutAssignment& assignment) {
        return assignment.view == view;
      });
      dropCard(view);
    } else if (card == nullptr && state != nullptr && view->workspace() != nullptr) {
      createCard(*state, view, view->workspace()->index());
      restackCards(*state);
    }
    if (state != nullptr) {
      layoutOutput(*state);
      wlr_output_schedule_frame(state->output->wlr());
    }
    assignShortcuts();
  }

  void Overview::onViewFloatingChanged(View* view) {
    if (switching()) {
      refreshSwitcher();
      return;
    }
    if (!m_active || view == nullptr || !view->mapped() || (view->pinned() && !m_spread)) {
      return;
    }
    // Rebuild, so the card takes the window's new place in the stack.
    rebuildCard(view);
    assignShortcuts();
  }

  void Overview::onViewUnmapped(View* view, bool animateClose) {
    if (switching()) {
      refreshSwitcher(view);
      return;
    }
    if (!m_active || view == nullptr) {
      return;
    }
    std::erase_if(m_shortcutAssignments, [view](const ShortcutAssignment& assignment) {
      return assignment.view == view;
    });
    if (m_pendingFocus == view) {
      m_pendingFocus = nullptr;
    }
    if (m_pressCard != nullptr && m_pressCard->view == view) {
      m_pressCard = nullptr;
    }
    if (m_pressTab == view) {
      m_pressTab = nullptr;
    }
    if (m_middlePressCard != nullptr && m_middlePressCard->view == view) {
      m_middlePressCard = nullptr;
    }
    if (m_drop.view == view) {
      m_drop.view = nullptr;
      m_drop.edge = 0;
      hideDropHint();
    }
    // A hidden window leaves the lifted group and the rows the tile goes back beside; the dragged window closing sends
    // the rest back where the group was.
    if (m_dragCard != nullptr && m_dragCard->view != view) {
      std::erase(m_dragTabGroup.tabs, view);
      std::ranges::replace(m_dragSourceHeights.views, view, nullptr);
    }
    if (m_dragCard != nullptr && m_dragCard->view == view) {
      if (!m_dragTabGroup.tabs.empty()) {
        landTabGroup(*view, std::exchange(m_dragTabGroup, {}), /*closing=*/true);
      }
      hideDropHint();
      finishDragNavigation(false);
      m_dragCard = nullptr;
      settleRowsOnActiveWorkspace();
      m_dragSourceWorkspace = nullptr;
      m_dragSourceWidth.reset();
      m_dragSourceHeights = {};
      m_drop = {};
      m_dropWorkspaceGroup = nullptr;
      m_server->cursor()->refreshInteractiveCursor();
    }
    Workspace* workspace = view->workspace();
    OutputState* state = stateForWorkspace(workspace);
    if (Card* card = findCard(view); card != nullptr && animateClose && !m_spread) {
      snapshotCardForClose(*card);
    }
    dropCard(view);
    // The overview keeps the focus chrome while it owns the seat, so a closed focused window hands focus to the nearest
    // survivor now rather than at zoom-out. Ask before layout detachment so the closing view still identifies its row
    // and column; the replacement is its predecessor, or the next neighbor at the leading edge.
    if (workspace != nullptr && workspace->focusedView() == view) {
      View* replacement = workspace->focusReplacementForRemoval(view);
      if (replacement != nullptr) {
        // The layout judges the pair once this column is gone, so the reveal this unblocks may only fit the survivor.
        workspace->noteRemovalOfFocusedColumn(workspace->layout().columnOf(view));
        if (workspace->active()) {
          m_server->focus().focusView(replacement, FocusReason::Startup);
        } else {
          workspace->setFocusedView(replacement);
          if (state != nullptr) {
            restackCards(*state);
          }
        }
      } else {
        workspace->setFocusedView(nullptr);
        if (state != nullptr) {
          restackCards(*state);
        }
      }
    }
    if (state != nullptr) {
      layoutOutput(*state);
      wlr_output_schedule_frame(state->output->wlr());
    }
    assignShortcuts();
  }

  void Overview::onViewWorkspaceChanged(View* view) {
    if (switching()) {
      refreshSwitcher();
      return;
    }
    if (!m_active || view == nullptr || !view->mapped()) {
      return;
    }
    if (view->pinned()) {
      onViewPinnedChanged(view);
      return;
    }

    Card* card = findCard(view);
    Workspace* workspace = view->workspace();
    OutputState* target = stateForWorkspace(workspace);
    if (card == nullptr) {
      if (target != nullptr) {
        createCard(*target, view, workspace->index());
        restackCards(*target);
        layoutOutput(*target);
        wlr_output_schedule_frame(target->output->wlr());
      }
      assignShortcuts();
      return;
    }

    OutputState* source = card->owner;
    if (target == nullptr) {
      if (m_pressCard == card) {
        m_pressCard = nullptr;
      }
      if (m_middlePressCard == card) {
        m_middlePressCard = nullptr;
      }
      dropCard(view);
      if (source != nullptr) {
        layoutOutput(*source);
        wlr_output_schedule_frame(source->output->wlr());
      }
      assignShortcuts();
      return;
    }

    card->workspaceIndex = workspace->index();
    if (source == target) {
      layoutOutput(*target);
      wlr_output_schedule_frame(target->output->wlr());
      assignShortcuts();
      return;
    }
    if (source == nullptr) {
      rebuildCard(view);
      assignShortcuts();
      return;
    }

    const auto it = std::ranges::find_if(source->cards, [card](const std::unique_ptr<Card>& candidate) {
      return candidate.get() == card;
    });
    if (it == source->cards.end()) {
      rebuildCard(view);
      assignShortcuts();
      return;
    }

    std::unique_ptr<Card> moved = std::move(*it);
    source->cards.erase(it);
    // A hidden card may skip shadow layout; release its source-output shadow before changing owners.
    destroyCardShadow(*moved);
    moved->owner = target;
    wlr_scene_node_reparent(&moved->root()->node, cardParent(*target));
    if (moved->miniTree != nullptr && target->stripMinis != nullptr) {
      wlr_scene_node_reparent(&moved->miniTree->node, target->stripMinis);
    }
    target->cards.emplace_back(std::move(moved));
    restackCards(*target);
    layoutOutput(*source);
    layoutOutput(*target);
    wlr_output_schedule_frame(source->output->wlr());
    wlr_output_schedule_frame(target->output->wlr());
    assignShortcuts();
  }

  void Overview::onWorkspaceActivated(WorkspaceGroup* group) {
    if (switching()) {
      refreshSwitcher();
      return;
    }
    if (!m_active || group == nullptr || group->active() == nullptr) {
      return;
    }
    if (m_navigationOutput == group->output()) {
      cancelNavigation();
    }
    OutputState* target = stateFor(group->output());
    if (target == nullptr) {
      return;
    }
    const auto row = static_cast<double>(group->active()->index());
    target->activeWorkspaceIndex = group->active()->index();
    if (std::abs(target->rowScroll.target() - row) < 0.001 && target->rowScroll.animating()) {
      return;
    }
    if (m_closing) {
      m_pendingFocus = nullptr;
    }
    animateRow(*target, row);
    assignShortcuts();
  }

  void Overview::onWorkspaceArranged(Workspace* workspace) {
    if (!m_active) {
      return;
    }
    if (OutputState* state = stateForWorkspace(workspace)) {
      layoutOutput(*state);
      refreshDragTarget();
      wlr_output_schedule_frame(state->output->wlr());
    }
  }

  void Overview::onWorkspaceInventoryChanged(WorkspaceGroup* group) {
    if (!m_active || group == nullptr) {
      return;
    }
    m_spreadLayoutDirty = true;
    if (m_navigationOutput == group->output()) {
      cancelNavigation();
    }
    // A row pruned mid-drag must not survive in the drop state: endDrag and the edge-scroll timer both resolve
    // the strip through it. The hint clears with it, like every other drop-state reset (onOutputRemoved).
    if (m_drop.workspace != nullptr && !workspaceRowAlive(m_drop.workspace)) {
      hideDropHint();
      m_drop = {};
    }
    OutputState* state = stateFor(group->output());
    if (state == nullptr) {
      return;
    }
    // Renumbering rows on one side of the active workspace must shift the filmstrip scroll by the same amount,
    // otherwise every surviving card visibly jumps even though its workspace identity did not move.
    if (Workspace* active = group->active()) {
      const double delta = static_cast<double>(active->index()) - static_cast<double>(state->activeWorkspaceIndex);
      state->activeWorkspaceIndex = active->index();
      state->rowScroll.translate(delta);
    }
    syncWorkspaceRows(*state, *group);
    layoutOutput(*state);
    wlr_output_schedule_frame(state->output->wlr());
    assignShortcuts();
  }

  void Overview::onFocusChanged() {
    if (switching()) {
      return;
    }
    if (!m_active) {
      return;
    }
    cancelNavigation();
    if (m_closing) {
      m_pendingFocus = nullptr;
    }
    // A focus restacks the real windows, hidden while the overview is up: the cards show the new order.
    for (const auto& state : m_outputs) {
      restackCards(*state);
    }
    applyProgress();
  }

  void Overview::onViewPresentationChanged(View* view) {
    if (switching()) {
      for (const auto& tile : m_switcher->tiles) {
        if (tile->card.view == view
            && view->minimized() != (tile->minimized != nullptr && tile->minimized->node.enabled)) {
          updateSwitchTile(*tile);
          break;
        }
      }
      return;
    }
    if (!m_active || view == nullptr || stateForWorkspace(view->workspace()) == nullptr) {
      return;
    }
    m_cardPresentationDirty = true;
  }

  void Overview::onDesktopLayerChanged(Output* output) {
    if (!m_active) {
      return;
    }
    if (OutputState* state = stateFor(output)) {
      // layoutOutput re-resolves the stack before placing the rows.
      layoutOutput(*state);
      wlr_output_schedule_frame(state->output->wlr());
    }
  }

  void Overview::onOutputRemoved(Output* output) {
    if (switching()) {
      cancelSwitcher();
      return;
    }
    if (m_spread && m_active) {
      // Close before an output or its workspace group can invalidate origins and card owners.
      forceClose();
      return;
    }
    if (m_navigationOutput == output) {
      // The output may already be tearing down its workspace group.
      m_navigationOutput = nullptr;
      cancelNavigation();
    }
    if (!m_active) {
      return;
    }
    const auto it = std::ranges::find_if(m_outputs, [output](const std::unique_ptr<OutputState>& state) {
      return state->output == output;
    });
    if (it == m_outputs.end()) {
      return;
    }
    if (m_drop.workspace != nullptr && stateForWorkspace(m_drop.workspace) == it->get()) {
      hideDropHint();
      m_drop = {};
    }
    if (m_dropWorkspaceGroup != nullptr && m_dropWorkspaceGroup->output() == output) {
      hideDropHint();
      m_dropWorkspaceGroup = nullptr;
    }
    if (m_dragCard != nullptr && m_dragCard->owner == it->get()) {
      if (!m_dragTabGroup.tabs.empty()) {
        landTabGroup(*m_dragCard->view, std::exchange(m_dragTabGroup, {}), /*closing=*/false);
      }
      hideDropHint();
      finishDragNavigation(false);
      m_dragCard = nullptr;
      settleRowsOnActiveWorkspace();
      m_dragSourceWorkspace = nullptr;
      m_dragSourceWidth.reset();
      m_dragSourceHeights = {};
      m_drop = {};
      m_dropWorkspaceGroup = nullptr;
      m_server->cursor()->refreshInteractiveCursor();
    }
    if (m_pressCard != nullptr && m_pressCard->owner == it->get()) {
      m_pressCard = nullptr;
    }
    if (m_middleOutput == output) {
      clearMiddlePress();
    }
    clearDesktop(**it);
    for (const auto& card : (*it)->cards) {
      destroyCard(card.get());
    }
    (*it)->cards.clear();
    destroyStateTree(**it);
    m_outputs.erase(it);
    if (m_outputs.empty()) {
      forceClose();
    } else {
      assignShortcuts();
    }
  }

  // -: hit testing

  Overview::Card* Overview::cardAt(double lx, double ly) {
    // Topmost first: later outputs and later cards paint over earlier ones.
    // Hit testing uses the same output clip as rendering. The dragged card is
    // reparented to the unclipped root and hits everywhere.
    for (const auto& state : std::views::reverse(m_outputs)) {
      PreviewMetrics metrics{};
      if (!previewMetrics(*state, *m_server, zoom(), metrics)) {
        continue;
      }
      for (const auto& card : std::views::reverse(state->cards)) {
        if (card->tree == nullptr || !card->tree->node.enabled || (m_spread && !card->spread.included)) {
          continue;
        }
        if (!m_spread && card.get() != m_dragCard && !boxContains(metrics.outputBox, lx, ly)) {
          continue;
        }
        if (card->spread.clip && !boxContains(*card->spread.clip, lx, ly)) {
          continue;
        }
        if (boxContains(card->presentedBox, lx, ly)) {
          return card.get();
        }
      }
    }
    return nullptr;
  }

  Overview::Card* Overview::closeButtonAt(double lx, double ly) {
    for (const auto& state : std::views::reverse(m_outputs)) {
      PreviewMetrics metrics{};
      if (!previewMetrics(*state, *m_server, zoom(), metrics)) {
        continue;
      }
      for (const auto& card : std::views::reverse(state->cards)) {
        const CardControls& controls = card->controls;
        if (card->tree == nullptr
            || !card->tree->node.enabled
            || controls.tree == nullptr
            || !controls.tree->node.enabled
            || !controls.closeShown) {
          continue;
        }
        if ((!m_spread && !boxContains(metrics.outputBox, lx, ly))
            || (card->spread.clip && !boxContains(*card->spread.clip, lx, ly))) {
          continue;
        }
        const wlr_fbox& presented = card->presentedBox;
        const double x = card->box.x + (lx - presented.x) * card->box.width / presented.width;
        const double y = card->box.y + (ly - presented.y) * card->box.height / presented.height;
        if (boxContains(controls.closeBox, x, y)) {
          return card.get();
        }
      }
    }
    return nullptr;
  }

  void Overview::updateCloseHover(double lx, double ly) {
    const Card* target = interactive() && m_dragCard == nullptr ? closeButtonAt(lx, ly) : nullptr;
    View* view = target != nullptr ? target->view : nullptr;
    if (view == m_closeHoverView) {
      return;
    }
    m_closeHoverView = view;
    m_server->cursor()->refreshInteractiveCursor();
    applyProgress();
  }

  View* Overview::tabAt(double lx, double ly) {
    OutputState* state = nullptr;
    size_t workspacePosition = 0;
    Workspace* workspace = workspaceAtPoint(lx, ly, &state, &workspacePosition, false, false);
    PreviewMetrics metrics{};
    if (workspace == nullptr || !previewMetrics(*state, *m_server, zoom(), metrics)) {
      return nullptr;
    }
    const wlr_fbox preview = previewPresentationBox(metrics, state->rowScroll.current(), workspacePosition);
    const std::optional<TabHit> hit = workspace->tabs().tabAt(
        metrics.outputBox.x + (lx - preview.x) / metrics.zoom, metrics.outputBox.y + (ly - preview.y) / metrics.zoom
    );
    return hit ? hit->tab : nullptr;
  }

  Workspace* Overview::workspaceAtPoint(
      double lx, double ly, OutputState** outState, size_t* outIndex, bool extendScrollingAxis, bool extendFilmstripEnds
  ) const {
    const bool floatingDrag = m_dragCard != nullptr && m_dragCard->view != nullptr && m_dragCard->view->floating();
    for (const auto& state : m_outputs) {
      PreviewMetrics metrics{};
      if (!previewMetrics(*state, *m_server, zoom(), metrics)) {
        continue;
      }
      WorkspaceGroup* group = state->output->workspaceGroup();
      if (group == nullptr) {
        continue;
      }
      // A preview can only own points on its own output, so a preview overhanging
      // a neighbour never steals its targets.
      if (!boxContains(metrics.outputBox, lx, ly)) {
        continue;
      }
      const bool horizontalWorkspaces = metrics.axis == WorkspaceAxis::Horizontal;
      for (size_t index = 0; index < state->workspaceBackgrounds.size(); ++index) {
        Workspace* workspace = group->workspaceAt(index);
        if (workspace == nullptr) {
          continue;
        }
        // Scrolling strips and floating drags can overhang the centered preview.
        // Their drop targets cover those margins; background clicks keep the preview hitbox.
        const bool extend = extendScrollingAxis && (workspace->scrollingLayout() != nullptr || floatingDrag);
        wlr_fbox box = previewPresentationBox(metrics, state->rowScroll.current(), index);
        if (extend) {
          if (horizontalWorkspaces) {
            box.y = metrics.outputBox.y;
            box.height = metrics.outputBox.height;
          } else {
            box.x = metrics.outputBox.x;
            box.width = metrics.outputBox.width;
          }
        }
        if (extendFilmstripEnds) {
          // The same dead-zone fix along the workspace axis, drop targeting only: the rows at either end of the
          // filmstrip claim the space out to the output edge, so a card dragged (or edge-scroll panned) past the
          // last preview still drops on the end workspace. Insertion gaps keep priority: workspaceGapAt runs
          // first and still owns the spaces between previews and the dynamic edge before row 0. Wheel, pointer
          // scroll and navigation lookups pass this false and keep their previous hitboxes.
          const size_t count = state->workspaceBackgrounds.size();
          if (index == 0) {
            if (horizontalWorkspaces) {
              const double end = box.x + box.width;
              box.x = metrics.outputBox.x;
              box.width = end - box.x;
            } else {
              const double end = box.y + box.height;
              box.y = metrics.outputBox.y;
              box.height = end - box.y;
            }
          }
          if (index + 1 == count) {
            if (horizontalWorkspaces) {
              box.width = metrics.outputBox.x + metrics.outputBox.width - box.x;
            } else {
              box.height = metrics.outputBox.y + metrics.outputBox.height - box.y;
            }
          }
        }
        if (!boxContains(box, lx, ly)) {
          continue;
        }
        if (outState != nullptr) {
          *outState = state.get();
        }
        if (outIndex != nullptr) {
          *outIndex = index;
        }
        return workspace;
      }
    }
    return nullptr;
  }

  WorkspaceGroup*
  Overview::workspaceGapAt(double lx, double ly, OutputState** outState, size_t* outIndex, wlr_box* outHintBox) {
    for (const auto& state : m_outputs) {
      PreviewMetrics metrics{};
      if (!previewMetrics(*state, *m_server, zoom(), metrics)) {
        continue;
      }
      WorkspaceGroup* group = state->output->workspaceGroup();
      if (group == nullptr || !group->dynamic() || group->workspaceCount() >= kMaxWorkspaces) {
        continue;
      }
      const bool horizontalWorkspaces = metrics.axis == WorkspaceAxis::Horizontal;
      const size_t previewCount = std::min(group->workspaceCount(), state->workspaceBackgrounds.size());
      for (size_t index = 0; index < previewCount; ++index) {
        const wlr_box lower = previewBox(metrics, state->rowScroll.current(), index);
        // Index zero has no preceding preview. Its insertion gap begins at the output edge, so dynamic workspaces can
        // also be inserted before the first preview.
        int before = 0;
        if (index == 0) {
          before = horizontalWorkspaces ? metrics.outputBox.x : metrics.outputBox.y;
        } else {
          const wlr_box upper = previewBox(metrics, state->rowScroll.current(), index - 1);
          before = horizontalWorkspaces ? upper.x + upper.width : upper.y + upper.height;
        }
        const int after = horizontalWorkspaces ? lower.x : lower.y;
        if (after <= before) {
          continue;
        }
        const wlr_box gap = horizontalWorkspaces ? wlr_box{before, lower.y, after - before, lower.height}
                                                 : wlr_box{lower.x, before, lower.width, after - before};
        wlr_box visible{};
        if (!wlr_box_intersection(&visible, &gap, &metrics.outputBox) || !boxContains(visible, lx, ly)) {
          continue;
        }
        if (outState != nullptr) {
          *outState = state.get();
        }
        if (outIndex != nullptr) {
          *outIndex = index;
        }
        if (outHintBox != nullptr) {
          // A bar across the gap: thin along the workspace axis, preview-sized across it.
          if (horizontalWorkspaces) {
            const int width = std::clamp(visible.width / 3, 4, 18);
            *outHintBox = {
                .x = visible.x + (visible.width - width) / 2,
                .y = visible.y,
                .width = width,
                .height = visible.height,
            };
          } else {
            const int height = std::clamp(visible.height / 3, 4, 18);
            *outHintBox = {
                .x = visible.x,
                .y = visible.y + (visible.height - height) / 2,
                .width = visible.width,
                .height = height,
            };
          }
        }
        return group;
      }
    }
    return nullptr;
  }

  Workspace* Overview::preferredWorkspace() const {
    Output* output = m_server->outputFromWlr(m_server->preferredOutput());
    if (output == nullptr || output->workspaceGroup() == nullptr) {
      return nullptr;
    }
    return output->workspaceGroup()->active();
  }

  void Overview::clearMiddlePress() {
    if (m_middleScrolling) {
      m_server->gestures()->endPointerScroll(true, 0);
    }
    const bool wasMiddleDragging = std::exchange(m_middleDragging, false);
    m_middlePressCard = nullptr;
    m_middleOutput = nullptr;
    m_pointerScrollButton = 0;
    m_middlePanning = false;
    m_middleScrolling = false;
    m_middleAccum = 0;
    if (wasMiddleDragging) {
      m_server->cursor()->refreshInteractiveCursor();
    }
  }

  // -: input

  bool Overview::hasPointerPress() const {
    // Presses consumed by the overview never reach the seat, including those below the drag threshold.
    return dragging()
        || m_pressCard != nullptr
        || m_pressWorkspace != nullptr
        || m_pressTab != nullptr
        || m_closePressView != nullptr
        || m_stripPressWorkspace != nullptr
        || m_spreadBackgroundPressed
        || m_spreadClosePressed;
  }

  bool Overview::handleButton(uint32_t button, bool pressed, double lx, double ly, uint32_t timeMsec) {
    if (switching()) {
      switcherButton(button, pressed, lx, ly);
      return true;
    }
    if (m_spread) {
      return handleSpreadButton(button, pressed, lx, ly);
    }
    if (pressed) {
      cancelNavigation();
    }
    if (!interactive()) {
      return true; // Swallow everything while zooming back in.
    }

    if (!pressed) {
      if (button == m_pointerScrollButton) {
        Card* card = m_middlePressCard;
        const bool closeCard = button == BTN_MIDDLE && !m_middleDragging;
        if (m_middleScrolling) {
          // A release settles the strip; clearMiddlePress() cancels whatever is still running.
          m_server->gestures()->endPointerScroll(false, timeMsec);
          m_middleScrolling = false;
        }
        clearMiddlePress();
        if (closeCard && card != nullptr && card->view != nullptr && card->view->mapped()) {
          card->view->requestClose();
        }
        return true;
      }
      if (button != BTN_LEFT) {
        return true;
      }
      if (View* pressed = std::exchange(m_closePressView, nullptr)) {
        if (const Card* target = closeButtonAt(lx, ly);
            target != nullptr && target->view == pressed && pressed->mapped()) {
          pressed->requestClose();
        }
        applyProgress();
        return true;
      }
      if (m_dragCard != nullptr) {
        endDrag(true);
        return true;
      }
      Card* card = m_pressCard;
      // The pressed row may have been pruned or lost its output while the button was held.
      Workspace* workspace = workspaceRowAlive(m_pressWorkspace) ? m_pressWorkspace : nullptr;
      View* tab = m_pressTab;
      m_pressCard = nullptr;
      m_pressWorkspace = nullptr;
      m_pressTab = nullptr;
      if (card != nullptr && card->view != nullptr && card->view->mapped()) {
        closeToWorkspace(card->view->workspace(), card->view);
      } else if (workspace != nullptr) {
        closeToWorkspace(workspace, tab != nullptr ? tab : workspace->focusedView());
      }
      return true;
    }

    Card* card = cardAt(lx, ly);
    if (button == BTN_MIDDLE || (button == BTN_RIGHT && config().overview.rightButtonPan)) {
      // Keep the original press and its target until that button is released.
      if (pointerScrollPressed()) {
        return true;
      }
      m_middlePressCard = card;
      Workspace* workspace = card != nullptr && card->view != nullptr
          ? card->view->workspace()
          : workspaceAtPoint(lx, ly, nullptr, nullptr, false, false);
      m_middleOutput = workspace != nullptr && workspace->group() != nullptr ? workspace->group()->output() : nullptr;
      m_middlePressX = lx;
      m_middlePressY = ly;
      m_middleAccum = 0;
      m_pointerScrollButton = button;
      m_middleDragging = false;
      m_middlePanning = false;
      m_middleScrolling = false;
      return true;
    }
    if (button != BTN_LEFT) {
      return true;
    }
    if (const Card* target = closeButtonAt(lx, ly)) {
      // A press on a close button closes on release over the same button; it never selects or drags the card.
      m_closePressView = target->view;
      applyProgress();
      return true;
    }

    m_pressCard = card;
    m_pressWorkspace = nullptr;
    m_pressTab = nullptr;
    m_pressX = lx;
    m_pressY = ly;
    if (card == nullptr) {
      m_pressWorkspace = workspaceAtPoint(lx, ly, nullptr, nullptr, false, false);
      m_pressTab = tabAt(lx, ly);
    }
    return true;
  }

  void Overview::handleMotion(double lx, double ly, uint32_t timeMsec, bool positionChanged) {
    if (switching()) {
      hoverSwitcher(switchTileAt(lx, ly));
      return;
    }
    if (!interactive()) {
      return;
    }
    updateCloseHover(lx, ly);
    const auto cardDragThresholdReached = [this, lx, ly] {
      const double dx = lx - m_pressX;
      const double dy = ly - m_pressY;
      return dx * dx + dy * dy >= kDragThreshold * kDragThreshold;
    };
    if (m_spread) {
      if (m_spreadDragCard != nullptr) {
        m_spreadDragX = lx;
        m_spreadDragY = ly;
        m_stripHover = stripTileAt(lx, ly);
        applyProgress();
        return;
      }
      if (m_pressCard != nullptr
          && !m_spreadClosePressed
          && config().overview.spread.workspaceStrip
          && !m_pressCard->view->pinned()
          && !m_pressCard->view->resolvedRules().blockMove.value_or(false)
          && cardDragThresholdReached()) {
        m_spreadDragCard = m_pressCard;
        m_spreadDragX = lx;
        m_spreadDragY = ly;
        m_stripHover = stripTileAt(lx, ly);
        m_server->cursor()->refreshInteractiveCursor();
        wlr_scene_node_raise_to_top(&m_spreadDragCard->root()->node);
        applyProgress();
        return;
      }
      // A stationary pointer refresh must not steal the selection from keyboard navigation.
      if (positionChanged) {
        if (Workspace* tile = stripTileAt(lx, ly); tile != m_stripHover) {
          m_stripHover = tile;
          applyProgress();
        }
        if (Card* card = cardAt(lx, ly)) {
          selectSpreadCard(card);
        }
      }
      return;
    }
    // The live target resolves through preferredOutput(), and the overview owns motion while it is up: repaint when
    // the pointer crosses outputs, whether by hand or through the warp a keybind performs to change output.
    if (Output* output = m_server->outputFromWlr(wlr_output_layout_output_at(m_server->outputLayout(), lx, ly));
        output != m_pointerOutput) {
      m_pointerOutput = output;
      activateLiveTarget();
      applyProgress();
    }
    if (pointerScrollPressed()) {
      const WorkspaceGroup* group = m_middleOutput != nullptr ? m_middleOutput->workspaceGroup() : nullptr;
      const bool horizontal = group != nullptr && group->workspaceAxis() == WorkspaceAxis::Horizontal;
      if (!m_middleDragging) {
        const double dx = lx - m_middlePressX;
        const double dy = ly - m_middlePressY;
        if (dx * dx + dy * dy < kMiddleDragThreshold * kMiddleDragThreshold) {
          return;
        }
        m_middleDragging = true;
        // Travel across the workspace axis pans the strip; travel along it steps rows.
        m_middlePanning = (std::abs(dx) > std::abs(dy)) != horizontal;
        if (m_middlePanning) {
          m_middleScrolling = m_server->gestures()->beginPointerScroll(m_middlePressX, m_middlePressY);
          if (m_middleScrolling) {
            m_server->gestures()->updatePointerScroll(dx, dy, timeMsec);
          }
        }
        m_middleAccum = 0;
        m_middlePressX = lx;
        m_middlePressY = ly;
        m_server->cursor()->refreshInteractiveCursor();
      }
      if (m_middlePanning) {
        if (m_middleScrolling) {
          m_server->gestures()->updatePointerScroll(lx - m_middlePressX, ly - m_middlePressY, timeMsec);
        }
        m_middlePressX = lx;
        m_middlePressY = ly;
        return;
      }
      m_middleAccum += horizontal ? lx - m_middlePressX : ly - m_middlePressY;
      m_middlePressX = lx;
      m_middlePressY = ly;
      while (m_middleAccum <= -kMiddleScrollStepPx) {
        m_middleAccum += kMiddleScrollStepPx;
        selectRelativeWorkspace(1, m_middleOutput);
      }
      while (m_middleAccum >= kMiddleScrollStepPx) {
        m_middleAccum -= kMiddleScrollStepPx;
        selectRelativeWorkspace(-1, m_middleOutput);
      }
      return;
    }
    if (m_dragCard != nullptr) {
      updateDrag(lx, ly);
      return;
    }
    if (m_pressCard == nullptr || !cardDragThresholdReached()) {
      return;
    }
    // `block_move`: the drag never starts, so the release acts as the card click it would have been.
    if (m_pressCard->view != nullptr
        && m_pressCard->view->mapped()
        && m_pressCard->view->resolvedRules().blockMove.value_or(false)) {
      return;
    }
    beginDrag();
    updateDrag(lx, ly);
  }

  bool Overview::selectRelativeWorkspace(int delta, Output* output) {
    if (switching()) {
      return false;
    }
    if (m_spread) {
      return false;
    }
    if (!interactive()) {
      return false;
    }
    if (output == nullptr) {
      output = m_server->outputFromWlr(m_server->preferredOutput());
    }
    if (output == nullptr || output->workspaceGroup() == nullptr) {
      return false;
    }
    WorkspaceGroup* group = output->workspaceGroup();
    if (group->active() == nullptr) {
      return false;
    }
    const int index = static_cast<int>(group->active()->index()) + delta;
    if (index < 0 || index >= static_cast<int>(group->workspaceCount())) {
      return false;
    }
    // select() lands in onWorkspaceActivated, which animates the filmstrip onto the new
    // workspace, so the caller does not have to arrange anything.
    group->select(group->workspaceAt(static_cast<size_t>(index)));
    return true;
  }

  bool Overview::handleAxisNotch(bool vertical, double direction, double lx, double ly) {
    if (switching()) {
      if (vertical || config().overview.switcher.style != SwitcherStyle::Grid) {
        selectSwitcher(direction > 0 ? 1 : -1);
      }
      return true;
    }
    if (m_spread) {
      return true;
    }
    if (m_dragCard != nullptr) {
      if (interactive() && !pointerScrollPressed()) {
        claimDragAxis(vertical, DragScrollOwner::Wheel);
        panDragNotch(vertical, direction < 0 ? -1 : 1);
        claimDragAxis(vertical, DragScrollOwner::Idle);
      }
      return true;
    }
    cancelNavigation();
    if (!interactive()) {
      return true;
    }
    Output* output = m_server->outputFromWlr(wlr_output_layout_output_at(m_server->outputLayout(), lx, ly));
    const WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
    const bool horizontalWorkspaces = group != nullptr && group->workspaceAxis() == WorkspaceAxis::Horizontal;
    const int sign = direction < 0 ? -1 : 1;
    // Wheel input commits discrete targets on its physical axis, unlike continuous touchpad navigation.
    if (vertical != horizontalWorkspaces) {
      selectRelativeWorkspace(sign, output);
      return true;
    }
    Workspace* workspace = workspaceAtPoint(lx, ly, nullptr, nullptr, true, false);
    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling == nullptr) {
      return true;
    }
    View* target = vertical ? workspace->focusVertical(sign) : workspace->focusAdjacent(sign);
    if (target == nullptr) {
      return true;
    }
    clearShortcutInput();
    if (workspace->active()) {
      m_server->focus().focusView(target, FocusReason::Gesture);
    } else {
      workspace->setFocusedView(target);
      if (OutputState* state = stateForWorkspace(workspace)) {
        restackCards(*state);
      }
    }
    const int column = scrolling->columnOf(target);
    if (column >= 0) {
      workspace->activateFocusedColumn();
      scrolling->snapVisible(column, workspace->scrollViewportExtent());
      workspace->markArrange(true);
    }
    return true;
  }

  Workspace* Overview::pointerScrollWorkspace(double lx, double ly) {
    if (m_spread) {
      return nullptr;
    }
    if (!interactive()) {
      return nullptr;
    }
    return workspaceAtPoint(lx, ly, nullptr, nullptr, true, false);
  }

  Workspace* Overview::navigationWorkspace() const {
    const WorkspaceGroup* group = m_navigationOutput != nullptr ? m_navigationOutput->workspaceGroup() : nullptr;
    if (group != nullptr) {
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (group->workspaceAt(index) == m_navigationWorkspace) {
          return m_navigationWorkspace;
        }
      }
    }
    return nullptr;
  }

  bool Overview::workspaceRowAlive(const Workspace* workspace) const {
    if (workspace == nullptr) {
      return false;
    }
    for (const auto& state : m_outputs) {
      const WorkspaceGroup* group = state->output != nullptr ? state->output->workspaceGroup() : nullptr;
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (group->workspaceAt(index) == workspace) {
          return true;
        }
      }
    }
    return false;
  }

  Output* Overview::dragOutput() const {
    auto* output =
        m_server->outputFromWlr(wlr_output_layout_output_at(m_server->outputLayout(), m_dragPointerX, m_dragPointerY));
    return output != nullptr && output->workspaceGroup() != nullptr ? output : nullptr;
  }

  void Overview::claimDragAxis(bool vertical, DragScrollOwner owner) {
    auto& current = m_dragOwners[vertical ? 1 : 0];
    if (owner == DragScrollOwner::Wheel) {
      // Keep the device until its stop, but start any further travel from the wheel's destination.
      (vertical ? m_scrollDy : m_scrollDx) = 0;
      if (current == DragScrollOwner::Finger || m_navigation.axis() == OverviewNavigation::Axis::Pending) {
        m_navigationStarted = false;
        m_navigation.reset();
      }
    }
    if (current != owner) {
      current = owner;
      if (!m_finishingDrag) {
        m_server->cursor()->updateDataDragEdgeScroll();
      }
    }
  }

  void Overview::finishDragNavigation(bool drop) {
    m_finishingDrag = true;
    m_server->cursor()->handleDataDragEnded();
    m_server->cursor()->resetWheelAccumulation();
    if (drop) {
      handleTouchpadFrame();
    }
    // The release time, not the last scroll event's, bleeds the speed of fingers that came to rest before the drop.
    endNavigation(!drop, monotonicMsec(), NavigationSource::Scroll);
    for (auto& stream : m_dragStreams) {
      stream.draining = true;
    }
    m_dragOwners = {};
    if (drop) {
      updateDrag(m_dragPointerX, m_dragPointerY);
    }
    m_finishingDrag = false;
  }

  void Overview::onNavigationDeviceDestroyed(wl_listener* listener, void* /*data*/) {
    Overview* self;
    self = wl_container_of(listener, self, m_navigationDeviceDestroy);
    self->cancelNavigation();
  }

  void Overview::cancelNavigation() { endNavigation(true, 0, m_navigationSource); }

  void Overview::beginNavigation(wlr_pointer* pointer, NavigationSource source, double lx, double ly) {
    if (switching()) {
      return;
    }
    if (m_spread || pointerScrollPressed() || (cardDragging() && source != NavigationSource::Scroll)) {
      return;
    }
    cancelNavigation();
    // A held card drag may still scroll: the touchpad finger stream must not be swallowed by the hold.
    // Pointer-button drags have their own path in handleMotion.
    const bool dragScroll = m_dragCard != nullptr && source == NavigationSource::Scroll;
    if (!interactive() || (dragging() && !dragScroll) || pointer == nullptr) {
      return;
    }
    Output* output = m_server->outputFromWlr(wlr_output_layout_output_at(m_server->outputLayout(), lx, ly));
    if (output == nullptr || output->workspaceGroup() == nullptr) {
      return;
    }
    m_navigationOutput = output;
    m_navigationHorizontalWorkspaces = output->workspaceGroup()->workspaceAxis() == WorkspaceAxis::Horizontal;
    m_navigationWorkspace =
        dragScroll ? dragScrollWorkspace(*output) : workspaceAtPoint(lx, ly, nullptr, nullptr, true, false);
    if (!dragScroll
        && (m_navigationWorkspace == nullptr || m_navigationWorkspace->group() != output->workspaceGroup())) {
      m_navigationWorkspace = output->workspaceGroup()->active();
    }
    m_navigationPointer = pointer;
    m_navigationDeviceDestroy.notify = onNavigationDeviceDestroyed;
    wl_signal_add(&pointer->base.events.destroy, &m_navigationDeviceDestroy);
    m_navigationSource = source;
    m_navigation.reset();
    m_navigationStarted = false;
  }

  void Overview::updateNavigation(double dx, double dy, uint32_t timeMsec) {
    if (m_navigationOutput == nullptr || !interactive()) {
      return;
    }
    m_navigation.update(dx, dy, timeMsec);
    const auto axis = m_navigation.axis();
    if (axis == OverviewNavigation::Axis::Pending) {
      return;
    }
    if (cardDragging()) {
      claimDragAxis(axis == OverviewNavigation::Axis::Vertical, DragScrollOwner::Finger);
    }
    OutputState* state = stateFor(m_navigationOutput);
    WorkspaceGroup* group = m_navigationOutput->workspaceGroup();
    if (state == nullptr || group == nullptr || group->active() == nullptr) {
      cancelNavigation();
      return;
    }
    const auto& overview = config().overview;
    const double factor =
        axis == OverviewNavigation::Axis::Horizontal ? overview.scrollFactorHorizontal : overview.scrollFactorVertical;
    const auto travel = OverviewNavigation::travelFor(m_navigationSource);
    if ((axis == OverviewNavigation::Axis::Horizontal) == m_navigationHorizontalWorkspaces) {
      if (!m_navigationStarted) {
        m_navigationStart = state->rowScroll.current();
        m_navigationScale = OverviewNavigation::travelScale(1.0, settledZoom(), factor, travel.workspace);
        m_navigationStarted = true;
      }
      const auto last = static_cast<double>(group->workspaceCount() - 1);
      // snap() also stops any settle still running on this output; row animations elsewhere and the zoom continue.
      const double rows = GesturePhysics::rubberBand(
          m_navigationStart + m_navigation.position() * m_navigationScale, 0.0, last, GesturePhysics::kOverscrollLimit
      );
      if (cardDragging()) {
        panDragRows(*m_navigationOutput, rows);
      } else {
        state->rowScroll.snap(rows);
        applyProgress();
      }
      return;
    }
    Workspace* workspace = navigationWorkspace();
    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling == nullptr) {
      return;
    }
    const auto viewport = static_cast<double>(workspace->scrollViewportExtent());
    if (!m_navigationStarted) {
      m_navigationStart = scrolling->scroll();
      m_navigationCentered = scrolling->centeredRest();
      m_navigationScale = OverviewNavigation::travelScale(viewport, settledZoom(), factor, travel.viewport);
      m_navigationStarted = true;
    }
    const auto maximum = static_cast<double>(scrolling->maxScroll(workspace->scrollViewportExtent()));
    // Centering an edge column parks the strip past the last column, so the band opens onto the scroll the gesture
    // started from: the fingers bring the strip back in, not the pan's first frame.
    const double position = GesturePhysics::rubberBand(
        m_navigationStart + m_navigation.position() * m_navigationScale, std::min(0.0, m_navigationStart),
        std::max(maximum, m_navigationStart), viewport * GesturePhysics::kOverscrollLimit
    );
    if (cardDragging()) {
      panDragStrip(*workspace, position, true);
    } else {
      scrolling->setInteractiveScroll(position);
      workspace->markArrange(false);
    }
  }

  void Overview::endNavigation(bool cancelled, uint32_t timeMsec, NavigationSource source) {
    if (source != m_navigationSource) {
      return;
    }
    Workspace* workspace = navigationWorkspace();
    Output* output = m_navigationOutput;
    // Clear the gesture before selecting or focusing below: both re-enter through onWorkspaceActivated and
    // onFocusChanged, which cancel the navigation belonging to this output.
    m_navigationOutput = nullptr;
    m_navigationWorkspace = nullptr;
    if (m_navigationPointer != nullptr) {
      wl_list_remove(&m_navigationDeviceDestroy.link);
      m_navigationPointer = nullptr;
    }
    m_scrollDx = m_scrollDy = 0;
    m_scrollStopX = m_scrollStopY = false;
    if (cardDragging() && m_navigation.axis() != OverviewNavigation::Axis::Pending) {
      claimDragAxis(m_navigation.axis() == OverviewNavigation::Axis::Vertical, DragScrollOwner::Idle);
    }
    const bool started = m_navigationStarted;
    m_navigationStarted = false;
    if (!started || output == nullptr) {
      return;
    }

    const bool alongWorkspaceAxis =
        (m_navigation.axis() == OverviewNavigation::Axis::Horizontal) == m_navigationHorizontalWorkspaces;
    if (!interactive()) {
      if (!alongWorkspaceAxis && workspace != nullptr) {
        if (ScrollingLayout* scrolling = workspace->scrollingLayout();
            scrolling != nullptr && scrolling->settleScroll()) {
          workspace->markArrange(false);
        }
      }
      return;
    }

    if (!cancelled) {
      m_navigation.update(0, 0, timeMsec);
    }
    const double projected = m_navigationStart + m_navigation.projectedPosition() * m_navigationScale;
    if (alongWorkspaceAxis) {
      OutputState* state = stateFor(output);
      WorkspaceGroup* group = output->workspaceGroup();
      if (state == nullptr || group == nullptr || group->active() == nullptr) {
        return;
      }
      const auto last = static_cast<double>(group->workspaceCount() - 1);
      if (cardDragging() && cancelled) {
        panDragRows(*output, m_navigationStart);
        return;
      }
      const int index = cancelled ? static_cast<int>(group->active()->index())
                                  : GesturePhysics::stepTarget(projected, 0, static_cast<int>(last));
      // Rubber-banded travel moves the filmstrip slower than the fingers, so the release carries the visible speed.
      const double position = m_navigationStart + m_navigation.position() * m_navigationScale;
      const double velocity = cancelled ? 0.0
                                        : m_navigation.velocity()
              * m_navigationScale
              * GesturePhysics::rubberBandDerivative(position, 0.0, last, GesturePhysics::kOverscrollLimit);
      // A held card shares the release animation. Only the drop can activate its destination.
      if (!cardDragging() && index != static_cast<int>(group->active()->index())) {
        group->select(group->workspaceAt(static_cast<size_t>(index)));
        state = stateFor(output);
      }
      if (state != nullptr) {
        animateRow(*state, static_cast<double>(index), velocity);
      }
      return;
    }
    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling == nullptr) {
      return;
    }
    const int viewport = workspace->scrollViewportExtent();
    const auto maximum = static_cast<double>(scrolling->maxScroll(viewport));
    if (cancelled) {
      // Cancellation restores the original rest, including a centered end column.
      scrolling->setScroll(
          m_navigationCentered ? m_navigationStart : std::clamp(m_navigationStart, 0.0, maximum), m_navigationCentered
      );
      workspace->markArrange(true);
      if (m_dragCard != nullptr) {
        refreshDragTarget();
      }
      return;
    }
    double bestDistance = std::numeric_limits<double>::max();
    double bestPosition = std::clamp(projected, 0.0, maximum);
    int bestColumn = -1;
    for (size_t index = 0; index < scrolling->columns().size(); ++index) {
      if (scrolling->columns()[index].views.empty()) {
        continue;
      }
      const auto column = static_cast<int>(index);
      for (const double position : scrolling->snapScrolls(column, viewport)) {
        const double distance = std::abs(position - projected);
        if (distance < bestDistance) {
          bestDistance = distance;
          bestPosition = position;
          bestColumn = column;
        }
      }
    }
    if (cardDragging()) {
      panDragStrip(*workspace, bestPosition, false);
      return;
    }
    // Match normal strip navigation: focus the outermost fully visible column
    // in the travel direction, retaining the selected card within that column.
    const int direction = projected >= scrolling->scroll() ? 1 : -1;
    const auto count = static_cast<int>(scrolling->columns().size());
    for (int index = bestColumn + direction; bestColumn >= 0 && index >= 0 && index < count; index += direction) {
      const double x = scrolling->columnX(index, viewport);
      const double width = scrolling->columnWidth(index, viewport);
      if (x < bestPosition || x + width > bestPosition + viewport) {
        break;
      }
      bestColumn = index;
    }
    View* target = workspace->focusedView();
    const bool focusMoved = bestColumn >= 0 && (target == nullptr || scrolling->columnOf(target) != bestColumn);
    if (focusMoved) {
      // A tab group is entered on the tab it shows, as a directional focus move enters it.
      target = columnEntry(scrolling->columns()[static_cast<size_t>(bestColumn)]);
    }
    scrolling->setScroll(bestPosition);
    // Do not activate a different workspace merely because its preview was
    // panned. Its selected card will receive focus if the user enters that row.
    if (target != nullptr) {
      if (workspace->active()) {
        m_server->focus().focusView(target, FocusReason::Gesture);
      } else {
        workspace->setFocusedView(target);
        if (OutputState* state = stateForWorkspace(workspace)) {
          restackCards(*state);
        }
      }
    }
    // The pan chose the column, so the centering policy says where it rests. A pan back on the focused column has no
    // side to derive, so the last focus move's pair is judged instead.
    if (focusMoved) {
      workspace->activateFocusedColumn();
    } else {
      workspace->reevaluateFocusedColumn();
    }
    workspace->markArrange(true);
  }

  void Overview::handleTouchpadAxis(
      wlr_pointer* pointer, bool vertical, double delta, uint32_t timeMsec, double lx, double ly
  ) {
    if (switching()) {
      if (vertical || config().overview.switcher.style != SwitcherStyle::Grid) {
        double& scroll = m_switcher->scroll;
        scroll = delta == 0 ? 0 : scroll + delta;
        if (std::abs(scroll) >= 24) {
          selectSwitcher(scroll > 0 ? 1 : -1);
          scroll = 0;
        }
      }
      return;
    }
    // A three-finger swipe owns the overview until it ends; finger scrolling cannot arrive during one anyway.
    if (m_navigationPointer != nullptr && m_navigationSource != NavigationSource::Scroll) {
      return;
    }
    if (pointer != m_navigationPointer) {
      if (delta == 0) {
        return;
      }
      beginNavigation(pointer, NavigationSource::Scroll, lx, ly);
    }
    if (m_navigationPointer == nullptr) {
      return;
    }
    if (cardDragging() && delta != 0) {
      trackDragAxis(pointer, vertical);
    }
    if (vertical) {
      m_scrollDy += delta;
      m_scrollStopY = delta == 0;
    } else {
      m_scrollDx += delta;
      m_scrollStopX = delta == 0;
    }
    m_scrollTime = timeMsec;
  }

  void Overview::handleTouchpadFrame() {
    if (m_navigationPointer == nullptr || m_navigationSource != NavigationSource::Scroll) {
      return;
    }
    if (m_scrollDx != 0 || m_scrollDy != 0) {
      updateNavigation(m_scrollDx, m_scrollDy, m_scrollTime);
    }
    const auto axis = m_navigation.axis();
    const bool stop = axis == OverviewNavigation::Axis::Horizontal ? m_scrollStopX
        : axis == OverviewNavigation::Axis::Vertical               ? m_scrollStopY
                                                                   : m_scrollStopX || m_scrollStopY;
    m_scrollDx = m_scrollDy = 0;
    m_scrollStopX = m_scrollStopY = false;
    if (stop) {
      endNavigation(false, m_scrollTime, NavigationSource::Scroll);
    }
  }

  void Overview::refreshShortcutMatches() {
    for (const auto& state : m_outputs) {
      for (const auto& card : state->cards) {
        if (card->shortcut.empty()) {
          continue;
        }
        const size_t matched = shortcutStartsWith(card->shortcut, m_shortcutInput) ? m_shortcutInput.size() : SIZE_MAX;
        const size_t oldDisplayed = card->shortcutMatched == SIZE_MAX ? 0 : card->shortcutMatched;
        const size_t newDisplayed = matched == SIZE_MAX ? 0 : matched;
        card->shortcutMatched = matched;
        if (oldDisplayed != newDisplayed) {
          renderCardShortcut(*card);
        }
      }
    }
    applyProgress();
    scheduleFrames();
  }

  void Overview::clearShortcutInput() {
    m_shortcutInput.clear();
    refreshShortcutMatches();
  }

  bool Overview::handleShortcutKey(uint32_t keysym) {
    if (!config().overview.shortcuts || dragging()) {
      return false;
    }
    if (!m_shortcutInput.empty() && keysym == XKB_KEY_BackSpace) {
      m_shortcutInput.pop_back();
      refreshShortcutMatches();
      return true;
    }
    if (!m_shortcutInput.empty() && keysym == XKB_KEY_Escape) {
      clearShortcutInput();
      return true;
    }

    const char character = shortcutCharacter(keysym);
    if (character == '\0' || std::ranges::none_of(config().overview.shortcutKeys, [character](char configured) {
          return asciiLower(configured) == character;
        })) {
      return false;
    }

    std::string candidate = m_shortcutInput + character;
    for (int attempt = 0; attempt < 2; ++attempt) {
      for (const auto& state : m_outputs) {
        for (const auto& card : state->cards) {
          if (card->shortcut.size() == candidate.size()
              && shortcutStartsWith(card->shortcut, candidate)
              && card->view != nullptr
              && card->view->mapped()) {
            closeToWorkspace(card->view->workspace(), card->view, true);
            return true;
          }
        }
      }
      for (const auto& state : m_outputs) {
        for (const auto& card : state->cards) {
          if (shortcutStartsWith(card->shortcut, candidate)) {
            m_shortcutInput = candidate;
            refreshShortcutMatches();
            return true;
          }
        }
      }
      if (m_shortcutInput.empty()) {
        break;
      }
      m_shortcutInput.clear();
      candidate.assign(1, character);
    }

    clearShortcutInput();
    return false;
  }

  bool Overview::handleKeybindAction(KeybindAction action) {
    if ((m_spread || switching()) && interactive()) {
      switch (action) {
      case KeybindAction::WindowFocusLeft:
      case KeybindAction::WindowFocusOrOutputLeft:
        return switching() ? switcherKey(XKB_KEY_Left) : handleSpreadKey(XKB_KEY_Left);
      case KeybindAction::WindowFocusRight:
      case KeybindAction::WindowFocusOrOutputRight:
        return switching() ? switcherKey(XKB_KEY_Right) : handleSpreadKey(XKB_KEY_Right);
      case KeybindAction::WindowFocusUp:
      case KeybindAction::WindowFocusOrOutputUp:
      case KeybindAction::WindowFocusOrWorkspaceUp:
        return switching() ? switcherKey(XKB_KEY_Up) : handleSpreadKey(XKB_KEY_Up);
      case KeybindAction::WindowFocusDown:
      case KeybindAction::WindowFocusOrOutputDown:
      case KeybindAction::WindowFocusOrWorkspaceDown:
        return switching() ? switcherKey(XKB_KEY_Down) : handleSpreadKey(XKB_KEY_Down);
      case KeybindAction::WindowFocusNext:
        return switching() ? switcherKey(XKB_KEY_Tab) : handleSpreadKey(XKB_KEY_Tab);
      case KeybindAction::WindowClose:
        return switching() ? switcherKey(XKB_KEY_Delete) : handleSpreadKey(XKB_KEY_Delete);
      default:
        break;
      }
    }
    const bool directional = action == KeybindAction::WindowFocusLeft
        || action == KeybindAction::WindowFocusRight
        || action == KeybindAction::WindowFocusOrOutputLeft
        || action == KeybindAction::WindowFocusOrOutputRight
        || action == KeybindAction::WindowFocusUp
        || action == KeybindAction::WindowFocusDown
        || action == KeybindAction::WindowFocusOrWorkspaceUp
        || action == KeybindAction::WindowFocusOrWorkspaceDown
        || action == KeybindAction::WindowFocusOrOutputUp
        || action == KeybindAction::WindowFocusOrOutputDown;
    const bool outputFocus = action == KeybindAction::OutputFocusLeft
        || action == KeybindAction::OutputFocusRight
        || action == KeybindAction::OutputFocusUp
        || action == KeybindAction::OutputFocusDown;

    if (m_closing && (directional || outputFocus)) {
      m_pendingFocus = nullptr;
    }

    if (directional && interactive() && !m_shortcutInput.empty()) {
      clearShortcutInput();
    }
    return false;
  }

  bool Overview::handleFallbackKey(uint32_t keysym, uint32_t modifiers) {
    if (switching()) {
      return switcherKey(keysym);
    }
    const uint32_t mods = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    if (!interactive() || (mods & ~(WLR_MODIFIER_SHIFT | WLR_MODIFIER_MOD5)) != 0) {
      return false;
    }
    // Once a search starts, a fast second digit belongs to the query, not a window badge.
    if (m_search.continueSearch(keysym, (mods & WLR_MODIFIER_SHIFT) != 0)) {
      return true;
    }
    if (mods == 0 && handleShortcutKey(keysym)) {
      return true;
    }
    if (!dragging() && m_search.start(keysym)) {
      if (!m_shortcutInput.empty()) {
        clearShortcutInput();
      }
      return true;
    }
    if (mods != 0) {
      return false;
    }
    if (m_spread) {
      return handleSpreadKey(keysym);
    }
    auto dispatch = [this](KeybindAction action) {
      Keybind bind;
      bind.action = action;
      return m_server->executeAction(bind);
    };
    // Local windows first, exactly like the composite focus actions. Only an arrow
    // pointing along the output's workspace axis falls through to a workspace step.
    const auto arrow = [this, &dispatch](int sign, bool horizontalArrow, KeybindAction action) {
      Workspace* workspace = preferredWorkspace();
      if (workspace == nullptr || workspace->group() == nullptr) {
        return true;
      }
      const bool alongWorkspaceAxis =
          (workspace->group()->workspaceAxis() == WorkspaceAxis::Horizontal) == horizontalArrow;
      const View* neighbor = horizontalArrow ? workspace->focusAdjacent(sign) : workspace->focusVertical(sign);
      if (neighbor != nullptr || !alongWorkspaceAxis) {
        return dispatch(action);
      }
      clearShortcutInput();
      selectRelativeWorkspace(sign, workspace->group()->output());
      return true;
    };
    switch (keysym) {
    case XKB_KEY_Escape:
      close();
      return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      clearShortcutInput();
      if (Workspace* workspace = preferredWorkspace()) {
        closeToWorkspace(workspace, workspace->focusedView());
      }
      return true;
    case XKB_KEY_Left:
      return arrow(-1, true, KeybindAction::WindowFocusLeft);
    case XKB_KEY_Right:
      return arrow(1, true, KeybindAction::WindowFocusRight);
    case XKB_KEY_Up:
      return arrow(-1, false, KeybindAction::WindowFocusUp);
    case XKB_KEY_Down:
      return arrow(1, false, KeybindAction::WindowFocusDown);
    default:
      return false;
    }
  }

  // -: drag

  void Overview::beginDrag() {
    Card* card = m_pressCard;
    m_pressCard = nullptr;
    m_pressWorkspace = nullptr;
    m_pressTab = nullptr;
    if (card == nullptr || card->view == nullptr || !card->view->mapped()) {
      return;
    }
    cancelNavigation();
    View* view = card->view;
    m_server->cursor()->resetWheelAccumulation();
    m_dragCard = card;
    m_dragPointerX = m_pressX;
    m_dragPointerY = m_pressY;
    m_dragOffsetX = m_pressX - card->presentedBox.x;
    m_dragOffsetY = m_pressY - card->presentedBox.y;
    m_dragSourceWorkspace = view->workspace();
    m_dragSourceColumn = -1;
    m_dragSourceRow = -1;
    m_dragSourceWidth.reset();
    m_dragSourceHeights = {};
    m_drop = {};
    m_dropWorkspaceGroup = nullptr;

    if (m_dragSourceWorkspace != nullptr && view->tiled()) {
      m_dragSourceHeights = captureColumnHeights(*m_dragSourceWorkspace, *view);
      // Lifted first, so the source position and width below are those of the group.
      m_dragTabGroup = liftTabGroup(*m_dragSourceWorkspace, *view);
      m_dragSourceColumn = m_dragSourceWorkspace->layout().columnOf(view);
      m_dragSourceRow = m_dragSourceWorkspace->layout().rowOf(view);
      m_dragSourceWidth = captureDropColumnWidth(*m_dragSourceWorkspace, view);
      if (m_dragSourceColumn >= 0) {
        // Detach so the source row closes the gap live, exactly like a normal
        // tile drag; arrange() re-lays that output's cards through the hook.
        m_dragSourceWorkspace->layoutDetach(view, true);
      }
    }
    wlr_scene_node_reparent(&card->tree->node, m_tree);
    wlr_scene_node_raise_to_top(&card->tree->node);
    PreviewMetrics metrics{};
    if (card->owner != nullptr && previewMetrics(*card->owner, *m_server, zoom(), metrics)) {
      layoutCard(*card, metrics, card->owner->rowScroll.current(), liveTargetView());
    }
    m_server->cursor()->refreshInteractiveCursor();
  }

  void Overview::refreshDragTarget() {
    if (cardDragging() && !m_finishingDrag) {
      updateDrag(m_dragPointerX, m_dragPointerY);
      // A preview can slide under a stationary pointer even within the same workspace's drop band.
      m_server->cursor()->updateDataDragEdgeScroll();
    }
  }

  bool Overview::filmstripEdgeScrolling(Output& output, double speedPxPerSec) {
    if (speedPxPerSec == 0) {
      return false;
    }
    OutputState* state = stateFor(&output);
    WorkspaceGroup* group = output.workspaceGroup();
    if (state == nullptr || group == nullptr || group->workspaceCount() < 2) {
      return false;
    }
    const double current = state->rowScroll.current();
    const auto last = static_cast<double>(group->workspaceCount() - 1);
    return speedPxPerSec < 0 ? current > 0 : current < last;
  }

  void Overview::advanceFilmstripEdgeScroll(Output& output, double speedPxPerSec, uint32_t elapsedMsec) {
    OutputState* state = stateFor(&output);
    WorkspaceGroup* group = output.workspaceGroup();
    PreviewMetrics metrics{};
    if (state == nullptr
        || group == nullptr
        || elapsedMsec == 0
        || !previewMetrics(*state, *m_server, zoom(), metrics)) {
      return;
    }
    // Neighbouring previews step one preview plus the gap along the workspace axis. The strip slides at
    // speedPxPerSec world px/s (visible at zoom in the overview); convert so the filmstrip's visible slide matches.
    const double step = (metrics.axis == WorkspaceAxis::Horizontal ? metrics.previewW : metrics.previewH) + metrics.gap;
    if (step <= 0) {
      return;
    }
    const double rowsPerSec = speedPxPerSec * metrics.zoom / step;
    const double current = state->rowScroll.current();
    const auto last = static_cast<double>(group->workspaceCount() - 1);
    const double next = std::clamp(current + rowsPerSec * static_cast<double>(elapsedMsec) / 1000.0, 0.0, last);
    if (next != current) {
      panDragRows(output, next);
    }
  }

  void Overview::updateDrag(double lx, double ly) {
    Card* card = m_dragCard;
    m_dragPointerX = lx;
    m_dragPointerY = ly;
    card->presentedBox.x = lx - m_dragOffsetX;
    card->presentedBox.y = ly - m_dragOffsetY;
    card->box.x = static_cast<int>(std::lround(card->presentedBox.x));
    card->box.y = static_cast<int>(std::lround(card->presentedBox.y));
    wlr_scene_node_set_position(&card->tree->node, card->box.x, card->box.y);
    presentPreviewNode(&card->tree->node, card->box, card->presentedBox);

    resolveDragTarget(lx, ly);
    retargetDragScroll();
  }

  void Overview::resolveDragTarget(double lx, double ly) {
    Card* card = m_dragCard;
    OutputState* state = nullptr;
    size_t workspaceIndex = 0;
    wlr_box workspaceHint{};
    if (WorkspaceGroup* group = workspaceGapAt(lx, ly, &state, &workspaceIndex, &workspaceHint)) {
      m_drop = {};
      m_dropWorkspaceGroup = group;
      m_dropWorkspaceIndex = workspaceIndex;
      showWorkspaceInsertHint(state->output, workspaceHint);
      scheduleFrames();
      return;
    }
    m_dropWorkspaceGroup = nullptr;

    size_t workspacePosition = 0;
    Workspace* workspace = workspaceAtPoint(lx, ly, &state, &workspacePosition, true, true);
    m_drop = {.workspace = workspace};
    if (workspace == nullptr || state == nullptr) {
      hideDropHint();
      scheduleFrames();
      return;
    }

    PreviewMetrics metrics{};
    if (!previewMetrics(*state, *m_server, zoom(), metrics)) {
      hideDropHint();
      return;
    }
    // Map the pointer out of the thumbnail and back into workspace world space.
    const wlr_fbox preview = previewPresentationBox(metrics, state->rowScroll.current(), workspacePosition);
    const double worldX = metrics.outputBox.x + (lx - preview.x) / metrics.zoom;
    const double worldY = metrics.outputBox.y + (ly - preview.y) / metrics.zoom;

    if (card->view->tiled()) {
      // The overview applies its own projection after target selection. Keep
      // strip hints attached to content that is outside the normal viewport but
      // visible in the overview margin. Other layouts retain their normal
      // usable-area bounds.
      const bool scrolling = workspace->scrollingLayout() != nullptr;
      m_drop = computeDropTarget(
          *workspace, worldX, worldY, card->view,
          DropTargetOptions{
              .clipHintToUsable = !scrolling,
              .reserveScrollingViewportEdges = false,
              .endpointGapsOutsideColumns = scrolling,
          }
      );
    } else {
      m_drop = {
          .workspace = workspace,
          .column = static_cast<int>(workspace->layout().columns().size()),
      };
    }
    if (m_drop.hintBox.width > 0 && m_drop.hintBox.height > 0) {
      showDropHint(m_drop.hintBox, metrics, state->rowScroll.current(), workspacePosition, state->output);
    } else {
      hideDropHint();
    }
    scheduleFrames();
  }

  void Overview::endDrag(bool drop, bool animate) {
    Card* card = m_dragCard;
    if (card == nullptr) {
      return;
    }
    finishDragNavigation(drop);
    View* view = card->view;
    WorkspaceGroup* insertionGroup = drop ? m_dropWorkspaceGroup : nullptr;
    Workspace* target = drop ? m_drop.workspace : nullptr;
    DropTarget targetDrop = m_drop;
    const wlr_box cardBox = card->box;
    const wlr_fbox releasedCardBox = card->presentedBox;
    OutputState* dropState = target != nullptr ? stateForWorkspace(target) : nullptr;

    const auto mapCardToWorld = [&](Workspace& landing, wlr_fbox& out) {
      OutputState* landingState = stateForWorkspace(&landing);
      PreviewMetrics metrics{};
      if (landingState == nullptr
          || !previewMetrics(*landingState, *m_server, zoom(), metrics)
          || metrics.zoom <= 0.0
          || releasedCardBox.width <= 0.0
          || releasedCardBox.height <= 0.0) {
        return false;
      }
      const wlr_fbox preview = previewPresentationBox(metrics, landingState->rowScroll.current(), landing.index());
      out = {
          .x = metrics.outputBox.x + (releasedCardBox.x - preview.x) / metrics.zoom,
          .y = metrics.outputBox.y + (releasedCardBox.y - preview.y) / metrics.zoom,
          .width = std::max(1.0, releasedCardBox.width / metrics.zoom),
          .height = std::max(1.0, releasedCardBox.height / metrics.zoom),
      };
      return true;
    };

    m_dragCard = nullptr;
    m_drop = {};
    m_dropWorkspaceGroup = nullptr;
    hideDropHint();
    m_server->cursor()->refreshInteractiveCursor();
    if (view == nullptr || !view->mapped()) {
      settleRowsOnActiveWorkspace();
      return;
    }

    bool insertedWorkspace = false;
    if (insertionGroup != nullptr) {
      target = insertionGroup->insertDynamicWorkspace(m_dropWorkspaceIndex);
      dropState = target != nullptr ? stateForWorkspace(target) : nullptr;
      if (target != nullptr && dropState != nullptr) {
        targetDrop = {
            .workspace = target,
            .column = 0,
        };
        insertedWorkspace = true;
      }
    }

    if (target != nullptr && target->layoutMode() == LayoutMode::Stacking && view->tiled()) {
      view->floatForStackingLayout();
    }
    if (target != nullptr && view->tiled()) {
      applyDrop(
          *m_server, *view, *target, targetDrop, m_dragSourceWidth.has_value() ? &*m_dragSourceWidth : nullptr,
          /*animate=*/animate
      );
    } else if (target != nullptr && dropState != nullptr && insertedWorkspace) {
      view->rememberFloatingPosition();
      if (view->workspace() != target) {
        view->moveToWorkspace(target);
      }
      if (view->floating()) {
        view->restoreFloatingPosition();
        const int targetX = view->layoutTargetX();
        const int targetY = view->layoutTargetY();
        wlr_fbox worldStart{};
        if (animate && mapCardToWorld(*target, worldStart)) {
          view->setPosition(static_cast<int>(std::lround(worldStart.x)), static_cast<int>(std::lround(worldStart.y)));
          view->animateTo(targetX, targetY);
        }
        target->syncViewPresentation(view);
      }
      m_server->focus().focusView(view, FocusReason::DragDrop);
    } else if (target != nullptr && dropState != nullptr) {
      // Floating: map the card origin back out of the thumbnail.
      PreviewMetrics metrics{};
      if (previewMetrics(*dropState, *m_server, zoom(), metrics)) {
        const wlr_box preview = previewBox(metrics, dropState->rowScroll.current(), target->index());
        const int x = metrics.outputBox.x + static_cast<int>(std::lround((cardBox.x - preview.x) / metrics.zoom));
        const int y = metrics.outputBox.y + static_cast<int>(std::lround((cardBox.y - preview.y) / metrics.zoom));
        if (view->workspace() != target) {
          view->moveToWorkspace(target);
          target->exitFullscreenForIncomingView(view);
        }
        if (view->floating()) {
          const FloatingPoint origin = view->grabbableOrigin({x, y}, view->floatingUsableArea());
          if (animate && (origin.x != x || origin.y != y)) {
            view->setPosition(x, y);
            view->animateTo(origin.x, origin.y);
          } else {
            view->setPosition(origin.x, origin.y);
          }
          view->rememberFloatingPosition();
        }
        // Cards are laid out from the presented box, which setPosition does not refresh.
        target->syncViewPresentation(view);
      }
    } else if (m_dragSourceWorkspace != nullptr && view->tiled() && m_dragSourceColumn >= 0) {
      // Cancelled or dropped on nothing: put the tile back where it came from.
      returnTile(
          *m_dragSourceWorkspace, *view, m_dragSourceColumn, m_dragSourceRow, m_dragSourceWidth, m_dragSourceHeights
      );
      if (animate) {
        m_dragSourceWorkspace->markArrange(true);
      } else {
        m_dragSourceWorkspace->arrange(false);
      }
    } else if (animate && view->floating() && view->workspace() != nullptr) {
      wlr_fbox worldStart{};
      if (mapCardToWorld(*view->workspace(), worldStart)) {
        const int origX = view->layoutTargetX();
        const int origY = view->layoutTargetY();
        view->setPosition(static_cast<int>(std::lround(worldStart.x)), static_cast<int>(std::lround(worldStart.y)));
        view->animateTo(origX, origY);
        view->workspace()->syncViewPresentation(view);
      }
    }
    if (!m_dragTabGroup.tabs.empty()) {
      landTabGroup(*view, std::exchange(m_dragTabGroup, {}), /*closing=*/false);
    }
    if (Workspace* landed = view->workspace(); landed != nullptr) {
      restoreColumnHeights(*landed, *view, m_dragSourceHeights, /*animate=*/animate);
      const auto& animation = config().animation;
      const bool animateMove =
          animate && animation.enabled && animation.windowsMove.enabled && animation.windowsMove.durationMs > 0;
      if (animateMove && view->tiled() && landed->layout().columnOf(view) >= 0) {
        // Seed the tiled motion from where the card was actually released rather than its old pre-drag slot.
        wlr_fbox worldStart{};
        if (mapCardToWorld(*landed, worldStart)) {
          const wlr_box worldBox{
              .x = static_cast<int>(std::lround(worldStart.x)),
              .y = static_cast<int>(std::lround(worldStart.y)),
              .width = std::max(1, static_cast<int>(std::lround(worldStart.width))),
              .height = std::max(1, static_cast<int>(std::lround(worldStart.height))),
          };
          view->presentTiledBox(worldStart);
          view->applyPresentation(worldBox);
        }
      }
    }

    m_dragSourceWorkspace = nullptr;
    m_dragSourceColumn = -1;
    m_dragSourceRow = -1;
    m_dragSourceWidth.reset();
    m_dragSourceHeights = {};
    // The card moved rows and scene parents; rebuilding is cheaper to reason
    // about than rebinding its surface listeners in place.
    rebuildCard(view);
    applyProgress();
    settleRowsOnActiveWorkspace();
  }

  void Overview::settleRowsOnActiveWorkspace() {
    for (const auto& state : m_outputs) {
      const WorkspaceGroup* group = state->output->workspaceGroup();
      if (group == nullptr || group->active() == nullptr) {
        continue;
      }
      const auto row = static_cast<double>(group->active()->index());
      if (std::abs(state->rowScroll.target() - row) >= 0.001) {
        animateRow(*state, row);
      }
    }
  }

  void Overview::syncWorkspaceRows(OutputState& state, WorkspaceGroup& group) {
    const bool grew = state.workspaceBackgrounds.size() < group.workspaceCount();
    while (state.workspaceBackgrounds.size() > group.workspaceCount()) {
      WorkspaceBackground background = std::move(state.workspaceBackgrounds.back());
      state.workspaceBackgrounds.pop_back();
      // The wallpaper copies go with the tree and drop out of their sources' mirrors.
      if (background.tree != nullptr) {
        wlr_scene_node_destroy(&background.tree->node);
      }
    }
    while (state.workspaceBackgrounds.size() < group.workspaceCount()) {
      state.workspaceBackgrounds.push_back(createWorkspaceBackground(state));
    }
    if (grew) {
      syncDesktopMirrors(state);
    }
    for (const auto& card : state.cards) {
      if (card->view != nullptr && card->view->workspace() != nullptr) {
        card->workspaceIndex = card->view->workspace()->index();
      }
    }
  }

  void Overview::showDropHint(
      const wlr_box& worldBox, const PreviewMetrics& metrics, double workspaceScroll, size_t workspaceIndex,
      Output* output
  ) {
    if (worldBox.width <= 0 || worldBox.height <= 0) {
      hideDropHint();
      return;
    }
    const double z = metrics.zoom;
    const wlr_box preview = previewBox(metrics, workspaceScroll, workspaceIndex);
    const wlr_box mappedBox{
        .x = preview.x + static_cast<int>(std::lround((worldBox.x - metrics.outputBox.x) * z)),
        .y = preview.y + static_cast<int>(std::lround((worldBox.y - metrics.outputBox.y) * z)),
        .width = std::max(1, static_cast<int>(std::lround(worldBox.width * z))),
        .height = std::max(1, static_cast<int>(std::lround(worldBox.height * z))),
    };
    wlr_box visibleBox{};
    if (!wlr_box_intersection(&visibleBox, &mappedBox, &metrics.outputBox)) {
      hideDropHint();
      return;
    }
    if (m_dropHint == nullptr) {
      m_dropHint = std::make_unique<HintRect>(*m_server, m_tree);
    }
    m_dropHint->show(
        output, visibleBox, static_cast<int>(std::lround(config().appearance.cornerRadius * metrics.zoom))
    );
    if (m_dragCard != nullptr && m_dragCard->tree != nullptr) {
      wlr_scene_node_raise_to_top(&m_dragCard->tree->node);
    }
  }

  void Overview::showWorkspaceInsertHint(Output* output, const wlr_box& box) {
    if (output == nullptr || box.width <= 0 || box.height <= 0) {
      hideDropHint();
      return;
    }
    if (m_dropHint == nullptr) {
      m_dropHint = std::make_unique<HintRect>(*m_server, m_tree);
    }
    m_dropHint->show(output, box, box.height / 2);
    if (m_dragCard != nullptr && m_dragCard->tree != nullptr) {
      wlr_scene_node_raise_to_top(&m_dragCard->tree->node);
    }
  }

  void Overview::hideDropHint() {
    if (m_dropHint != nullptr) {
      m_dropHint->hideImmediate();
    }
  }

} // namespace umbriel
