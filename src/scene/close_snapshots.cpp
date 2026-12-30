#include "scene/close_snapshots.h"

#include "config/store.h"
#include "core/animation_clock.h"
#include "core/log.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/update_batch.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  }

  CloseSnapshot::CloseSnapshot(
      AnimationClock& clock, EffectRegistry& effects, CloseSnapshotId id, DesktopOutput* output,
      CloseSnapshotCapture capture, CloseSnapshotOverrides overrides
  )
      : m_clock(clock), m_effects(effects), m_id(id), m_tree(capture.tree), m_content(capture.content),
        m_output(output), m_event(overrides.event), m_effect(std::move(overrides.effect)),
        m_overviewCard(overrides.overviewCard), m_captured(capture.box), m_canvasX(m_tree->node.x),
        m_canvasY(m_tree->node.y), m_frame(capture.frame), m_borders(std::move(capture.borders)),
        m_shadow(capture.shadow) {
    // Undo the parent's map to retain the node-local correction when its canvas
    // moves. Workspace offsets must not discard an interrupted resize's scale.
    const auto localPresentation = [](wlr_scene_node* node) {
      int lx = 0;
      int ly = 0;
      wlr_scene_node_coords(node, &lx, &ly);
      const wlr_box origin{lx, ly, 1, 1};
      wlr_fbox presented{};
      wlr_scene_node_get_presentation_box(node, &origin, &presented);
      wlr_fbox parentPresentation{static_cast<double>(lx), static_cast<double>(ly), 1, 1};
      if (node->parent != nullptr) {
        wlr_scene_node_get_presentation_box(&node->parent->node, &origin, &parentPresentation);
      }
      return wlr_fbox{
          (presented.x - parentPresentation.x) / parentPresentation.width,
          (presented.y - parentPresentation.y) / parentPresentation.height,
          presented.width / parentPresentation.width,
          presented.height / parentPresentation.height,
      };
    };
    m_capturedPresentation = localPresentation(m_overviewCard ? &m_content->node : &m_tree->node);
    if (m_shadow.tree != nullptr) {
      m_capturedShadowPresentation = localPresentation(&m_shadow.tree->node);
    }

    m_builtinFade = config().animation.enabled
        && m_event == AnimationEvent::WindowsOut
        && overrides.style != WindowAnimationStyle::Slide;
    m_blurBackground =
        output != nullptr && m_tree->node.parent == output->layerTree(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND);
    // Retained until destruction so pruning the last runtime root on reload
    // cannot drop the capture exclusion this closing copy still needs.
    const fx_effect_requirements requirements = wlr_scene_node_effect_requirements(&m_tree->node);
    m_retainedPersistent = requirements.persistent;
    m_retainedInPlace = requirements.in_place;
    m_retainedLight = requirements.light;
    m_effects.retainRequirements(requirements);
    if (m_shadow.node != nullptr) {
      m_shadowWidth = m_shadow.node->width;
      m_shadowHeight = m_shadow.node->height;
      m_shadowHole = m_shadow.node->clipped_region.area;
    }
    if (!m_overviewCard && m_captured.width > 0 && m_captured.height > 0) {
      const wlr_box clip{.x = 0, .y = 0, .width = m_captured.width, .height = m_captured.height};
      wlr_scene_tree_set_clip(m_content, &clip);
    }
    struct CaptureCtx {
      std::vector<Buffer>* buffers;
    } ctx{&m_buffers};
    wlr_scene_node_for_each_buffer(
        &m_tree->node,
        [](wlr_scene_buffer* buffer, int, int, void* data) {
          auto& ctx = *static_cast<CaptureCtx*>(data);
          int width = buffer->dst_width;
          int height = buffer->dst_height;
          if (width <= 0 || height <= 0) {
            width = buffer->buffer != nullptr ? buffer->buffer->width : 0;
            height = buffer->buffer != nullptr ? buffer->buffer->height : 0;
          }
          ctx.buffers->push_back({
              .node = buffer,
              .baseOpacity = buffer->opacity,
              .x = buffer->node.x,
              .y = buffer->node.y,
              .width = width,
              .height = height,
          });
        },
        &ctx
    );
    const auto captureNodes = [&](auto&& visit, wlr_scene_tree* tree) -> void {
      wlr_scene_node* node;
      wl_list_for_each(node, &tree->children, link) {
        if (node->type == WLR_SCENE_NODE_TREE) {
          visit(visit, wlr_scene_tree_from_node(node));
        } else if (node->type == WLR_SCENE_NODE_RECT) {
          auto* rect = wlr_scene_rect_from_node(node);
          m_rects.push_back(
              {rect,
               {rect->color[0], rect->color[1], rect->color[2], rect->color[3]},
               {node->x, node->y, rect->width, rect->height},
               {rect->corners.top_left, rect->corners.top_right, rect->corners.bottom_right, rect->corners.bottom_left}}
          );
        } else if (node->type == WLR_SCENE_NODE_BLUR) {
          auto* blur = wlr_scene_blur_from_node(node);
          m_blurs.push_back({
              blur,
              blur->alpha,
              {node->x, node->y, blur->width, blur->height},
              {blur->corners.top_left, blur->corners.top_right, blur->corners.bottom_right, blur->corners.bottom_left},
          });
        }
      }
    };
    captureNodes(captureNodes, m_tree);
    m_alpha.snap(1.0);
    if (overrides.held) {
      m_held = true;
      return;
    }
    m_alpha.retarget(0.0, overrides.durationMs, overrides.curve);

    if (m_effects.animationEffect(m_event, m_effect ? &*m_effect : nullptr) == nullptr) {
      if (overrides.style == WindowAnimationStyle::Slide) {
        m_slide.snap(0.0);
        m_slide.retarget(80.0, overrides.durationMs, overrides.curve);
      } else if (overrides.style == WindowAnimationStyle::Zoom) {
        m_shrinkTo = 0.5;
      } else if (overrides.style == WindowAnimationStyle::Popin) {
        m_shrinkTo = std::clamp(overrides.scale, 0.1, 1.0);
      }
    }
  }

  CloseSnapshot::~CloseSnapshot() {
    m_clock.remove(this);
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_destroy(&m_shadow.tree->node);
    }
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
    if (m_blurBackground && m_output != nullptr) {
      m_output->markBlurBackgroundDirty();
    }
    m_effects.releaseRequirements(
        {.persistent = m_retainedPersistent, .in_place = m_retainedInPlace, .light = m_retainedLight}
    );
  }

  void CloseSnapshot::applyShrink(int width, int height) {
    // Every border in a snapshot comes from one window, so the first one carries its ring.
    const BorderSnapshot captured = m_borders.empty() ? BorderSnapshot{} : m_borders.front();
    // Once the box is thinner than its own ring, shrink the ring with it so the decorated geometry collapses
    // continuously instead of disappearing in one frame.
    const int fullExtent = captured.innerWidth + captured.outerWidth;
    const double ringScale =
        fullExtent > 0 ? std::clamp(static_cast<double>(std::min(width, height)) / (2 * fullExtent), 0.0, 1.0) : 1.0;
    const int innerWidth = static_cast<int>(std::lround(captured.innerWidth * ringScale));
    const int outerWidth = static_cast<int>(std::lround(captured.outerWidth * ringScale));
    const int radius = static_cast<int>(std::lround(captured.cornerRadius * ringScale));
    const int padding = static_cast<int>(std::lround(captured.padding * ringScale));
    const auto shrunk = [](int value, int extent, int captured) {
      return captured > 0 ? static_cast<int>(std::lround(static_cast<double>(value) * extent / captured)) : 0;
    };
    ChromeFrame frame = m_frame;
    frame.extension = {
        .top = shrunk(m_frame.extension.top, height, m_captured.height),
        .bottom = shrunk(m_frame.extension.bottom, height, m_captured.height),
        .left = shrunk(m_frame.extension.left, width, m_captured.width),
        .right = shrunk(m_frame.extension.right, width, m_captured.width),
    };
    const BorderRing ring = makeFrameRing(
        width, height, frame,
        {.outerRadius = radius,
         .innerWidth = static_cast<float>(innerWidth),
         .outerWidth = static_cast<float>(outerWidth),
         .padding = padding}
    );
    const bool ringVisible = innerWidth + outerWidth > 0;
    const FrameExtension wrapped = frame.borderExtension();
    wlr_box treeClip = m_borders.empty() || !ringVisible
        ? wlr_box{-wrapped.left, -wrapped.top, width + wrapped.left + wrapped.right, height + wrapped.top + wrapped.bottom}
        : ring.box;
    // A frozen drag deformation draws past the box by its slot's expand.
    const int expand = wlr_scene_node_animation_expand(&m_tree->node);
    treeClip = {treeClip.x - expand, treeClip.y - expand, treeClip.width + 2 * expand, treeClip.height + 2 * expand};
    wlr_scene_tree_set_clip(m_tree, &treeClip);

    if (m_content != nullptr && m_captured.width > 0 && m_captured.height > 0) {
      // Scale the frozen buffers into the shrinking box just like a live view's presented resize. The windows_out
      // AnimatedValue remains the sole lifecycle clock.
      const double scaleX = static_cast<double>(width) / m_captured.width;
      const double scaleY = static_cast<double>(height) / m_captured.height;
      for (const Buffer& buffer : m_buffers) {
        wlr_scene_node_set_position(
            &buffer.node->node, static_cast<int>(std::lround(buffer.x * scaleX)),
            static_cast<int>(std::lround(buffer.y * scaleY))
        );
        wlr_scene_buffer_set_dest_size(
            buffer.node, std::max(1, static_cast<int>(std::lround(buffer.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(buffer.height * scaleY)))
        );
      }
      for (const Rect& rect : m_rects) {
        wlr_scene_node_set_position(
            &rect.node->node, static_cast<int>(std::lround(rect.box.x * scaleX)),
            static_cast<int>(std::lround(rect.box.y * scaleY))
        );
        wlr_scene_rect_set_size(
            rect.node, std::max(1, static_cast<int>(std::lround(rect.box.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(rect.box.height * scaleY)))
        );
        const auto radius = [&](size_t corner) {
          return static_cast<int>(std::lround(rect.radii[corner] * std::min(scaleX, scaleY)));
        };
        wlr_scene_rect_set_corner_radii(rect.node, corner_radii_new(radius(0), radius(1), radius(2), radius(3)));
      }
      for (const Blur& blur : m_blurs) {
        wlr_scene_node_set_position(
            &blur.node->node, static_cast<int>(std::lround(blur.box.x * scaleX)),
            static_cast<int>(std::lround(blur.box.y * scaleY))
        );
        wlr_scene_blur_set_size(
            blur.node, std::max(1, static_cast<int>(std::lround(blur.box.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(blur.box.height * scaleY)))
        );
        const auto radius = [&](size_t corner) {
          return static_cast<int>(std::lround(blur.radii[corner] * std::min(scaleX, scaleY)));
        };
        wlr_scene_blur_set_corner_radii(blur.node, corner_radii_new(radius(0), radius(1), radius(2), radius(3)));
      }
      if (m_content != m_tree) {
        const wlr_box contentClip{0, 0, width, height};
        wlr_scene_tree_set_clip(m_content, &contentClip);
      }
    }

    for (auto& border : m_borders) {
      wlr_scene_node_set_enabled(&border.node->node, ringVisible);
      applyBorderGeometry(border.node, ring, innerWidth, outerWidth);
    }
    if (m_shadow.node != nullptr) {
      const int dw = width - m_captured.width;
      const int dh = height - m_captured.height;
      wlr_scene_tree_set_clip(m_shadow.tree, nullptr);
      wlr_scene_shadow_set_size(m_shadow.node, std::max(0, m_shadowWidth + dw), std::max(0, m_shadowHeight + dh));
      clipped_region shadowClip = m_shadow.node->clipped_region;
      shadowClip.area = {
          m_shadowHole.x,
          m_shadowHole.y,
          std::max(0, m_shadowHole.width + dw),
          std::max(0, m_shadowHole.height + dh),
      };
      wlr_scene_shadow_set_clipped_region(m_shadow.node, shadowClip);
    }
  }

  void CloseSnapshot::applyPresentation() {
    if (!m_visible) {
      // An empty output clip keeps a custom shader's feedback history alive without compositing; a plain snapshot is
      // disabled.
      constexpr wlr_box kEmpty{0, 0, 0, 0};
      const bool animated = wlr_scene_node_set_animation_output_clip(&m_tree->node, &kEmpty);
      wlr_scene_node_set_enabled(&m_tree->node, animated);
      if (m_shadow.tree != nullptr) {
        wlr_scene_node_set_enabled(&m_shadow.tree->node, false);
      }
      return;
    }
    const bool shrinks = m_shrinkTo < 1.0 && m_captured.width > 0 && m_captured.height > 0;
    const double closeProgress = 1.0 - std::clamp(m_alpha.current(), 0.0, 1.0);
    const double scale = shrinks ? std::lerp(1.0, m_shrinkTo, closeProgress) : 1.0;
    if (m_overviewCard) {
      // Transform the complete card about its centre, leaving the parent output clip fixed. Keep the fractional
      // correction that mapped the card's rounded layout onto the output pixels at capture time.
      const auto& base = m_capturedPresentation;
      const double dx = base.x + m_captured.width * base.width * (1.0 - scale) * 0.5;
      const double dy = base.y + m_captured.height * base.height * (1.0 - scale) * 0.5 + m_slide.current();
      if (!wlr_scene_node_set_fractional_transform(&m_content->node, dx, dy, base.width * scale, base.height * scale)) {
        kLog.error("failed to transform overview close snapshot");
      }
      return;
    }
    const int width = std::max(1, static_cast<int>(std::lround(m_captured.width * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(m_captured.height * scale)));
    const int x = m_canvasX + (shrinks ? (m_captured.width - width) / 2 : 0);
    const int y =
        m_canvasY + (shrinks ? (m_captured.height - height) / 2 : 0) + static_cast<int>(std::lround(m_slide.current()));
    wlr_scene_node_set_position(&m_tree->node, x, y);
    if (!wlr_scene_node_set_fractional_transform(
            &m_tree->node, m_capturedPresentation.x + m_fractionalOffsetX,
            m_capturedPresentation.y + m_fractionalOffsetY, m_capturedPresentation.width, m_capturedPresentation.height
        )) {
      kLog.error("failed to store fractional close snapshot presentation");
    }
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_set_position(&m_shadow.tree->node, x, y);
      if (!wlr_scene_node_set_fractional_transform(
              &m_shadow.tree->node, m_capturedShadowPresentation.x + m_fractionalOffsetX,
              m_capturedShadowPresentation.y + m_fractionalOffsetY, m_capturedShadowPresentation.width,
              m_capturedShadowPresentation.height
          )) {
        kLog.error("failed to store fractional close snapshot shadow presentation");
      }
    }
    (void)wlr_scene_node_set_animation_output_clip(&m_tree->node, nullptr);
    wlr_scene_node_set_enabled(&m_tree->node, true);
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_set_enabled(&m_shadow.tree->node, true);
    }
    if (shrinks) {
      applyShrink(width, height);
      return;
    }
    wlr_scene_tree_set_clip(m_tree, nullptr);
    if (m_shadow.tree != nullptr) {
      wlr_scene_tree_set_clip(m_shadow.tree, nullptr);
    }
  }

  void
  CloseSnapshot::present(int canvasX, int canvasY, bool visible, double fractionalOffsetX, double fractionalOffsetY) {
    m_canvasX = canvasX;
    m_canvasY = canvasY;
    m_visible = visible;
    m_fractionalOffsetX = fractionalOffsetX;
    m_fractionalOffsetY = fractionalOffsetY;
    const SceneUpdateBatch batch(m_tree->node);
    applyPresentation();
  }

  void CloseSnapshot::setPadFade(float fade) {
    const float clamped = std::clamp(fade, 0.0F, 1.0F);
    if (m_padFade && clamped == *m_padFade) {
      return;
    }
    m_padFade = clamped;
    applyFade();
  }

  void CloseSnapshot::setFadeReference(float reference) {
    m_fadeReference = std::clamp(reference, 0.0F, 1.0F);
    applyFade();
  }

  void CloseSnapshot::applyFade() {
    // The captured nodes already carry the owner's fade at capture time, so only the change since then is applied.
    float multiplier = 1.0F;
    if (m_padFade) {
      multiplier = m_fadeReference > 0.001F ? *m_padFade / m_fadeReference : 0.0F;
    }
    if (!(multiplier > 0.0F)) {
      multiplier = 0.0F;
    }
    if (multiplier == m_fadeMultiplier) {
      return;
    }
    m_fadeMultiplier = multiplier;
    // A held snapshot shows its captured frame unchanged.
    if (!m_held) {
      const SceneUpdateBatch batch(m_tree->node);
      applyOpacity();
    }
  }

  void CloseSnapshot::reparent(wlr_scene_tree* parent) {
    if (parent == nullptr) {
      return;
    }
    // Shadow first, so the copies still draw above it.
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_reparent(&m_shadow.tree->node, parent);
    }
    wlr_scene_node_reparent(&m_tree->node, parent);
  }

  void CloseSnapshot::applyOpacity() {
    // Overshooting curves can push this out of range; wlr_scene_buffer_set_opacity asserts opacity is in [0, 1].
    const float rawAlpha = std::clamp(static_cast<float>(m_alpha.current()), 0.0F, 1.0F);
    // A lifecycle shader fades the whole snapshot at once, so its buffers and borders stay opaque under it.
    const bool composited =
        m_effects.lifecycleEffect(m_event, m_effect ? &*m_effect : nullptr, m_builtinFade) != nullptr;
    const bool builtInSlide = !composited && m_slide.target() != m_slide.from();
    // Keep the moving snapshot visible long enough for slide to read as motion. Fade keeps the configured timeline.
    const float lifecycle = composited ? 1.0F : (builtInSlide ? std::sqrt(rawAlpha) : rawAlpha);
    // An owner's fade scales every captured node, even inside a composite: the shader API has no group-opacity
    // uniform, so it fades each contribution rather than the composed image. The multiplier is relative to the fade
    // the capture already carries, so it can exceed 1 while an interrupted show finishes and restore the pixels.
    const float alpha = lifecycle * m_fadeMultiplier;
    for (const Buffer& buffer : m_buffers) {
      wlr_scene_buffer_set_opacity(buffer.node, std::clamp(buffer.baseOpacity * alpha, 0.0F, 1.0F));
    }
    for (const Rect& rect : m_rects) {
      auto color = rect.color;
      for (float& channel : color) {
        channel *= alpha;
      }
      wlr_scene_rect_set_color(rect.node, color.data());
    }
    for (const Blur& blur : m_blurs) {
      wlr_scene_blur_set_alpha(blur.node, std::clamp(blur.baseAlpha * alpha, 0.0F, 1.0F));
    }
    for (auto& border : m_borders) {
      float innerColor[4];
      float outerColor[4];
      premultiplied(innerColor, border.innerColor, alpha);
      premultiplied(outerColor, border.outerColor, alpha);
      wlr_scene_border_set_colors(border.node, innerColor, outerColor);
    }
    if (m_shadow.node != nullptr) {
      auto color = m_shadow.color;
      color[3] = std::clamp(color[3] * (builtInSlide ? alpha : rawAlpha * m_fadeMultiplier), 0.0F, 1.0F);
      wlr_scene_shadow_set_color(m_shadow.node, color.data());
    }
  }

  bool CloseSnapshot::tickAnimations(double nowMsec) {
    if (m_held) {
      if (!m_heldSinceMsec) {
        m_heldSinceMsec = nowMsec;
      }
      m_held = nowMsec - *m_heldSinceMsec < kMaxCloseHoldMs;
      return m_held;
    }
    const bool movedAlpha = m_alpha.tick(nowMsec);
    const bool movedSlide = m_slide.tick(nowMsec);
    m_effects.bindAnimation(&m_tree->node, m_event, m_alpha, -1.0F, m_effect ? &*m_effect : nullptr, m_builtinFade);

    if (!movedAlpha && !movedSlide) {
      return false;
    }
    // The snapshot and its background blur need only one visibility walk.
    const SceneUpdateBatch batch(m_tree->node);
    applyOpacity();
    applyPresentation();
    if (m_blurBackground && m_output != nullptr) {
      m_output->markBlurBackgroundDirty();
    }
    return m_alpha.animating() || m_slide.animating();
  }

  CloseSnapshots::CloseSnapshots(
      AnimationClock& clock, EffectRegistry& effects, std::function<void(DesktopOutput&)> windowClosed
  )
      : m_clock(clock), m_effects(effects), m_windowClosed(std::move(windowClosed)) {}

  CloseSnapshots::~CloseSnapshots() = default;

  CloseSnapshotId
  CloseSnapshots::add(DesktopOutput* output, CloseSnapshotCapture capture, CloseSnapshotOverrides overrides) {
    if (!overrides.held && overrides.durationMs <= 0) {
      if (capture.shadow.tree != nullptr) {
        wlr_scene_node_destroy(&capture.shadow.tree->node);
      }
      wlr_scene_node_destroy(&capture.tree->node);
      return kInvalidCloseSnapshot;
    }
    const CloseSnapshotId id = m_nextId++;
    m_snapshots.push_back(
        std::make_unique<CloseSnapshot>(m_clock, m_effects, id, output, std::move(capture), std::move(overrides))
    );
    m_clock.add(m_snapshots.back().get());
    return id;
  }

  CloseSnapshot* CloseSnapshots::find(CloseSnapshotId id) const {
    const auto it = std::ranges::find_if(m_snapshots, [id](const auto& snapshot) { return snapshot->id() == id; });
    return it != m_snapshots.end() ? it->get() : nullptr;
  }

  bool CloseSnapshots::windowClosingOn(const DesktopOutput* output) const {
    return output != nullptr && std::ranges::any_of(m_snapshots, [output](const auto& snapshot) {
             return snapshot->windowCloseOutput() == output && snapshot->hasActiveAnimations();
           });
  }

  void CloseSnapshots::reap() {
    std::erase_if(m_snapshots, [this](const auto& snapshot) {
      if (snapshot->hasActiveAnimations()) {
        return false;
      }
      if (DesktopOutput* output = snapshot->windowCloseOutput()) {
        m_windowClosed(*output);
      }
      return true;
    });
  }

  void CloseSnapshots::drop(const DesktopOutput& output) {
    std::erase_if(m_snapshots, [&output](const auto& snapshot) { return snapshot->animatesOn(&output); });
  }

  void CloseSnapshots::clear() { m_snapshots.clear(); }

} // namespace umbriel
