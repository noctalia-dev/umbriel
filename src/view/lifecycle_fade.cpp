#include "view/lifecycle_fade.h"

#include "config/config.h"
#include "config/window_animation_style.h"
#include "scene/effect_registry.h"
#include "view/animation_rules.h"
#include "view/foreign_toplevel.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace umbriel {

  namespace {
    // Distance the built-in windows_in "slide" style starts an opener below its resting position.
    constexpr int kOpenSlidePx = 60;
  } // namespace

  LifecycleFade::LifecycleFade(View& view, const ViewServices& services)
      : m_view(view), m_effectRegistry(services.scene.effects) {}

  bool LifecycleFade::composited() const {
    // The taper shader only changes the shape. Minimize opacity stays on the surfaces.
    if (!m_fade.animating() || m_minimizing) {
      return false;
    }
    return m_custom || (event() != AnimationEvent::Scratchpad && m_builtinFade);
  }

  AnimationEvent LifecycleFade::event() const {
    return (m_view.inScratchpad() || m_scratchpadRestore) ? AnimationEvent::Scratchpad : AnimationEvent::WindowsIn;
  }

  void LifecycleFade::cancel() {
    const bool wasAnimating = m_fade.animating();
    endMinimize();
    m_fade.snap(1.0);
    m_scratchpadRestore = false;
    m_view.opacity().setFadeAlpha(1.0F);
    releaseOpening();
    // A snapped fade stops reporting progress; re-sync so the tick's gate
    // cannot leave the in-flight fade binding frozen at its last partial progress.
    if (wasAnimating) {
      m_view.effectBindings().sync();
    }
  }

  bool LifecycleFade::opening() const {
    return m_view.mapped()
        && event() == AnimationEvent::WindowsIn
        && !m_minimizing
        && m_fade.animating()
        && m_fade.target() > m_fade.from()
        && !m_view.presentation().sizeGrabActive();
  }

  void LifecycleFade::releaseOpening(bool completed, bool pointerTakeover) {
    if (!pointerTakeover) {
      dropInset();
    }
    if (completed) {
      m_view.floatingSize().adoptClientSize();
      if (m_view.mapped()) {
        m_view.presentation().sync();
      }
    }
  }

  bool LifecycleFade::tiledOpening() const {
    return m_view.mapped()
        && event() == AnimationEvent::WindowsIn
        && m_view.placement().tiled()
        && !m_view.role().scheduledFullscreen()
        && m_view.ownWorkspace() != nullptr
        && m_view.ownWorkspace()->layout().columnOf(&m_view) >= 0
        && m_fade.animating()
        && m_fade.target() > m_fade.from();
  }

  bool LifecycleFade::fullscreenOpening() const {
    return m_view.mapped()
        && event() == AnimationEvent::WindowsIn
        && m_view.role().scheduledFullscreen()
        && m_fade.animating()
        && m_fade.target() > m_fade.from();
  }

  bool LifecycleFade::floatingOpening() const {
    return opening() && !m_view.placement().tiled() && !m_view.role().scheduledFullscreen();
  }

  wlr_fbox LifecycleFade::floatingOpeningBox() const {
    // The position the window rests at, or is animating through; its scene node carries the inset instead.
    const wlr_box geometry = m_view.role().geometry();
    return {
        .x = m_view.motion().posX().current(),
        .y = m_view.motion().posY().current(),
        .width = static_cast<double>(geometry.width),
        .height = static_cast<double>(geometry.height),
    };
  }

  bool LifecycleFade::usesMinimizeTarget() const {
    return minimizeInsetActive() && m_minimizeTarget && config().animation.windowsMinimize.scale < 1.0;
  }

  float LifecycleFade::minimizeAlpha(float progress) const {
    if (!usesMinimizeTarget()) {
      return progress;
    }
    // Keep the window legible until the trailing edge reaches the target.
    const float t = std::clamp(progress * 4.0F, 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
  }

  wlr_fbox LifecycleFade::minimizeTargetBox(wlr_fbox box, double progress) {
    wlr_fbox target = fractionalBox(*m_minimizeTarget);
    const auto transpose = [](wlr_fbox& rect) {
      std::swap(rect.x, rect.y);
      std::swap(rect.width, rect.height);
    };
    if (m_minimizeHorizontally) {
      transpose(box);
      transpose(target);
    }

    const double fit = std::min({target.width / box.width, target.height / box.height, 1.0});
    const double width = std::max(1.0, box.width * fit);
    const double height = std::max(1.0, box.height * fit);
    const double x = target.x + (target.width - width) / 2.0;
    const double y = target.y + (target.height - height) / 2.0;

    // Both ends follow the same clock, so reversing a moving window retraces the bend. Without a shader
    // both ends move together and the window still fits the target.
    const bool taper = m_effectRegistry.minimizeTaperShader() != nullptr;
    const double lead = taper ? progress * progress * progress : progress;
    const double trail = taper ? progress * (2.0 - progress) : progress;
    const bool below = y + height / 2.0 >= box.y + box.height / 2.0;
    const double first = below ? trail : lead;
    const double last = below ? lead : trail;
    const double top = std::lerp(y, box.y, first);
    const double bottom = std::lerp(y + height, box.y + box.height, last);
    const double leftA = std::lerp(x, box.x, first);
    const double rightA = std::lerp(x + width, box.x + box.width, first);
    const double leftB = std::lerp(x, box.x, last);
    const double rightB = std::lerp(x + width, box.x + box.width, last);

    // Keep scene damage tight around the bent window, with the shader's spans relative to that box.
    const double left = std::min(leftA, leftB);
    wlr_fbox bounds{left, top, std::max(rightA, rightB) - left, bottom - top};
    const auto relative = [&](double edge) { return static_cast<float>((edge - left) / bounds.width); };
    m_minimizeEdges = {relative(leftA), relative(rightA), relative(leftB), relative(rightB)};
    if (m_minimizeHorizontally) {
      transpose(bounds);
    }
    return bounds;
  }

  wlr_fbox LifecycleFade::insetBox(const wlr_fbox& box) {
    wlr_fbox presented = box;
    if (minimizeInsetActive()) {
      const double progress = std::clamp(m_fade.current(), 0.0, 1.0);
      const double scale = config().animation.windowsMinimize.scale;
      if (usesMinimizeTarget() && box.width > 0 && box.height > 0) {
        return minimizeTargetBox(box, progress);
      }
      // Scale the box about the bottom center of the usable area, from `scale` up to rest; 1.0 leaves it in place.
      const double factor = std::lerp(scale, 1.0, progress);
      const wlr_box usable = m_view.floatingGeometry().usableArea();
      const double pointX = usable.x + (usable.width / 2.0);
      const double pointY = usable.y + usable.height;
      presented.x = pointX + ((box.x - pointX) * factor);
      presented.y = pointY + ((box.y - pointY) * factor);
      presented.width = box.width * factor;
      presented.height = box.height * factor;
    } else if (insetActive()) {
      const double progress = std::clamp(m_fade.current(), 0.0, 1.0);
      const double scale = std::lerp(m_openingScale, 1.0, progress);
      presented.width = box.width * scale;
      presented.height = box.height * scale;
      presented.x = box.x + (box.width - presented.width) / 2;
      presented.y = box.y + (box.height - presented.height) / 2 + std::lerp(m_openingSlide, 0.0, progress);
    }
    presented.width = std::max(1.0, presented.width);
    presented.height = std::max(1.0, presented.height);
    return presented;
  }

  void LifecycleFade::dropInset() {
    if (!insetPending()) {
      return;
    }
    m_openingScale = 1.0;
    m_openingSlide = 0;
    if (!m_view.mapped()) {
      return;
    }
    // The inset moved the node off its resting origin; the caller settles the size.
    if (m_view.role().scheduledFullscreen()) {
      const wlr_box area = m_view.fullscreen().layoutBox();
      if (area.width > 0 && area.height > 0) {
        m_view.motion().setScenePosition(area.x, area.y);
      }
      return;
    }
    if (m_view.placement().tiled()
        && m_view.ownWorkspace() != nullptr
        && m_view.ownWorkspace()->layout().columnOf(&m_view) >= 0) {
      const wlr_box slot = m_view.ownWorkspace()->projection().tiledBox(&m_view);
      m_view.motion().setScenePosition(slot.x, slot.y);
    } else if (!m_view.placement().tiled()) {
      const wlr_fbox rest = floatingOpeningBox();
      m_view.motion().setScenePosition(rest.x, rest.y);
    }
  }

  void LifecycleFade::beginMinimize() {
    if (!wlr_scene_node_set_input_transparent(&m_view.sceneTree()->node, m_view.minimize().minimized())) {
      wl_resource_post_no_memory(m_view.role().surface()->resource);
    }
    if (!m_minimizing) {
      // From rest a minimize starts fully drawn and a restore fully hidden; a reversal continues from where it is.
      dropInset();
      m_fade.snap(m_view.minimize().minimized() ? 1.0 : 0.0);
      m_minimizing = true;
      m_minimizeTarget = m_view.foreign().minimizeRectangle();
      if (m_minimizeTarget) {
        const wlr_box area = m_view.floatingGeometry().usableArea();
        const double x = m_minimizeTarget->x + m_minimizeTarget->width / 2.0 - area.x;
        const double y = m_minimizeTarget->y + m_minimizeTarget->height / 2.0 - area.y;
        m_minimizeHorizontally = std::min(x, area.width - x) < std::min(y, area.height - y);
      }
    }
    m_custom = false;
    m_scratchpadRestore = false;
    const auto& minimize = config().animation.windowsMinimize;
    m_fade.retarget(m_view.minimize().minimized() ? 0.0 : 1.0, minimize.durationMs, minimize.curve);
    m_view.opacity().setFadeAlpha(minimizeAlpha(static_cast<float>(m_fade.current())));
    if (minimizeInsetActive()) {
      m_view.presentation().presentBox(floatingOpeningBox());
    }
    m_view.scheduleFrame();
  }

  void LifecycleFade::endMinimize() {
    if (!m_minimizing) {
      return;
    }
    const bool inset = minimizeInsetActive();
    m_minimizing = false;
    wlr_scene_node_set_input_transparent(&m_view.sceneTree()->node, false);
    if (m_view.minimize().minimized()) {
      m_view.setNodeEnabled(false);
    }
    if (m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->focusMemory().finishHandOver();
    }
    m_fade.snap(1.0);
    m_view.opacity().setFadeAlpha(1.0F);
    if (inset && m_view.mapped()) {
      const wlr_fbox rest = floatingOpeningBox();
      m_view.motion().setScenePosition(rest.x, rest.y);
      m_view.presentation().finishSizeAnimation();
    }
  }

  void LifecycleFade::deferTiledOpening() {
    if (m_tiledOpeningDeferred || !m_view.mapped()) {
      return;
    }
    m_tiledOpeningDeferred = true;
    m_fade.snap(0.0);
    m_view.opacity().setFadeAlpha(0.0F);
    m_view.setNodeEnabled(false);
    m_view.effectBindings().sync();
  }

  void LifecycleFade::resumeTiledOpening() {
    if (!m_tiledOpeningDeferred) {
      return;
    }
    m_tiledOpeningDeferred = false;
    if (!m_view.mapped()) {
      return;
    }

    const auto [open, animates] = resolveOpening();
    forgetInset();
    if (animates) {
      startOpening(open);
    } else {
      show();
    }
    m_view.setNodeEnabled(m_view.ownWorkspaceShown());
    m_view.effectBindings().sync();
  }

  void LifecycleFade::animateTo(float toAlpha, int durationMs, const AnimationCurve& curve) {
    m_scratchpadRestore = false;
    m_custom = m_view.inScratchpad() && m_effectRegistry.animationEffect(AnimationEvent::Scratchpad) != nullptr;
    m_fade.snap(m_view.opacity().fadeAlpha());
    m_fade.retarget(toAlpha, durationMs, curve);
    m_view.scheduleFrame();
  }

  void LifecycleFade::beginScratchpadRestore(int durationMs, const AnimationCurve& curve) {
    // The view has already left the pad, so its membership can no longer choose the event: the restore is the second
    // half of the pad's fade and keeps its slot, its effect and its curve.
    m_scratchpadRestore = true;
    m_custom = m_effectRegistry.animationEffect(AnimationEvent::Scratchpad) != nullptr;
    m_view.opacity().setFadeAlpha(0.0F);
    m_fade.snap(0.0);
    m_fade.retarget(1.0, durationMs, curve);
    m_view.scheduleFrame();
  }

  bool LifecycleFade::minimizeInsetActive() const {
    return m_minimizing && !m_view.placement().tiled() && !m_view.role().scheduledFullscreen();
  }

  void LifecycleFade::windowMapped() { m_tiledOpeningDeferred = false; }

  void LifecycleFade::forgetInset() {
    m_openingScale = 1.0;
    m_openingSlide = 0;
  }

  void LifecycleFade::leaveScratchpadSlot() {
    if (!m_fade.animating()) {
      m_scratchpadRestore = false;
    }
  }

  void LifecycleFade::show() {
    m_fade.snap(1.0);
    m_view.opacity().setFadeAlpha(1.0F);
  }

  LifecycleFade::Opening LifecycleFade::resolveOpening() {
    const auto& animation = config().animation;
    const ResolvedWindowRule& rules = m_view.rules().resolved();
    const AnimationConfig::WindowsIn open = ruledWindowsIn(rules);
    const std::string* inEffect = ruledEffect(rules, AnimationEvent::WindowsIn);
    const bool enabled = animation.enabled && open.enabled;
    const bool customShader = m_effectRegistry.animationEffect(AnimationEvent::WindowsIn, inEffect) != nullptr;
    m_custom = enabled && customShader;
    m_builtinFade = enabled && !customShader && !open.isSlide();
    m_slide = open.isSlide();
    return {.animation = open, .animates = enabled && (open.style != WindowAnimationStyle::None || customShader)};
  }

  void LifecycleFade::startOpening(const AnimationConfig::WindowsIn& open) {
    m_fade.snap(0.0);
    m_fade.retarget(1.0, open.durationMs, open.curve);
    m_view.opacity().setFadeAlpha(0.0F);
    if (!m_custom && (open.style == WindowAnimationStyle::Popin || open.style == WindowAnimationStyle::Zoom)) {
      m_openingScale = std::clamp(open.style == WindowAnimationStyle::Zoom ? 0.5 : open.scale, 0.0, 1.0);
    }
    m_view.scheduleFrame();
  }

  void LifecycleFade::open() {
    const auto [open, animates] = resolveOpening();
    const Workspace* workspace = m_view.ownWorkspace();
    const bool fullscreen = m_view.role().scheduledFullscreen();
    const bool tiledMember =
        m_view.placement().tiled() && !fullscreen && workspace != nullptr && workspace->layout().columnOf(&m_view) >= 0;
    if (!animates) {
      show();
      return;
    }
    if (tiledMember && (workspace->arrangePending() || m_tiledOpeningDeferred)) {
      // The admitting arrange places a tiled member and starts its windows_in in the final slot, alongside any
      // windows_move reflow that makes room for it. An overview card follows that same reveal. When no arrange is
      // pending, an arrange already ran during this map (a placement rule cancelled a startup fullscreen request)
      // and placed the view; hiding it now would wait for that arrange again.
      deferTiledOpening();
      return;
    }
    startOpening(open);
    // Fullscreen and floating windows apply the inset to the box they rest in on every fade tick: the output box
    // the arrange after this map assigns, or the float's position at the size its client draws by then.
    if (!m_custom && open.style == WindowAnimationStyle::Slide) {
      m_openingSlide = kOpenSlidePx;
    }
    if (insetPending() && fullscreen) {
      const wlr_box area = m_view.fullscreen().layoutBox();
      m_view.motion().setLayoutTarget(area.x, area.y);
      m_view.presentation().presentBox(area);
    } else if (insetPending() && !m_view.placement().tiled()) {
      m_view.presentation().presentBox(floatingOpeningBox());
    }
  }

  void LifecycleFade::presentStep() {
    const bool appearing = m_view.mapped() && event() == AnimationEvent::WindowsIn && m_fade.target() > m_fade.from();
    const bool fullscreen = m_view.role().scheduledFullscreen();
    const bool tiled = m_view.placement().tiled();
    const Workspace* workspace = m_view.ownWorkspace();
    const auto settle = [this] {
      dropInset();
      m_view.presentation().finishSizeAnimation();
    };
    if (m_minimizing) {
      if (!m_fade.animating()) {
        endMinimize();
      } else if (minimizeInsetActive()) {
        m_view.presentation().presentBox(floatingOpeningBox());
      }
      return;
    }
    if (!appearing) {
      return;
    }
    if (fullscreen) {
      // A fullscreen opener is presented inside the output box its layout assigned, which the arrange that follows
      // its map owns, and a floating one inside its position at the size its client draws now. Styles without an inset
      // leave the node where it rests.
      if (!insetPending()) {
        return;
      }
      if (fullscreenOpening()) {
        m_view.presentation().presentBox(m_view.fullscreen().layoutBox());
      } else {
        settle();
      }
    } else if (!tiled) {
      if (!insetPending()) {
        return;
      }
      if (floatingOpening()) {
        m_view.presentation().presentBox(floatingOpeningBox());
      } else {
        settle();
      }
    } else if (
        workspace != nullptr && workspace->layout().columnOf(&m_view) >= 0 && !m_view.presentation().layoutMotion()
    ) {
      // A fresh tiled opener owns its final slot while the fade runs. After a later admission, an already positioned
      // opener can instead receive intermediate logical boxes from windows_move. Popin/zoom applies its inset to
      // either box, and a custom shader stays composed over the lifecycle presentation.
      if (tiledOpening()) {
        m_view.presentation().presentTiledBox(workspace->projection().tiledBox(&m_view));
      } else {
        settle();
      }
    }
  }

  LifecycleFade::Step LifecycleFade::tick(double nowMsec) {
    if (!m_fade.tick(nowMsec)) {
      return {};
    }
    m_custom = m_custom
        && m_fade.animating()
        && m_effectRegistry.animationEffect(
               event(),
               event() == AnimationEvent::Scratchpad ? nullptr
                                                     : ruledEffect(m_view.rules().resolved(), AnimationEvent::WindowsIn)
           ) != nullptr;
    const float rawAlpha = std::clamp(static_cast<float>(m_fade.current()), 0.0F, 1.0F);
    const bool builtInSlide = event() == AnimationEvent::WindowsIn && !m_minimizing && !m_custom && m_slide;
    // Keep the window visible through more of its travel so slide is clearly distinct from fade.
    const float alpha = builtInSlide ? std::sqrt(rawAlpha) : rawAlpha;
    m_view.opacity().setFadeAlpha(m_minimizing ? minimizeAlpha(alpha) : alpha);
    m_view.presentation().notifyOverview();
    presentStep();
    return {
        .active = m_fade.animating(),
        .opened = m_view.mapped()
            && event() == AnimationEvent::WindowsIn
            && !m_fade.animating()
            && m_fade.target() > m_fade.from(),
    };
  }

} // namespace umbriel
