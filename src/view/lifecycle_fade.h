#pragma once

#include "config/config.h"
#include "core/animated_value.h"

#include <array>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class EffectRegistry;
  class View;
  enum class AnimationEvent : unsigned;
  struct ViewServices;

  // The fade a window appears, minimizes and comes back from a scratchpad with, and the inset it starts from.
  class LifecycleFade {
  public:
    LifecycleFade(View& view, const ViewServices& services);

    LifecycleFade(const LifecycleFade&) = delete;
    LifecycleFade& operator=(const LifecycleFade&) = delete;

    void windowMapped();
    void forgetInset();
    // Fade a window in as it maps.
    void open();
    // Show the window without a fade.
    void show();
    // Keep a fresh tiled opener invisible from map until the admitting arrange places it. Resuming starts a fresh
    // windows_in at that slot.
    void deferTiledOpening();
    void resumeTiledOpening();
    bool tiledOpeningDeferred() const { return m_tiledOpeningDeferred; }
    void cancel();
    void animateTo(float toAlpha, int durationMs, const AnimationCurve& curve);
    // Fade a window in as it leaves a scratchpad for its workspace: the second half of the fade that removed it. Bound
    // to the scratchpad event even though its pad membership is already gone.
    void beginScratchpadRestore(int durationMs, const AnimationCurve& curve);
    // True for a window that opens fullscreen: the layout owns the output box it rests in, windows_in owns the
    // scaled box it is presented at until the fade ends.
    bool fullscreenOpening() const;
    bool minimizeFading() const { return m_minimizing; }
    // The lifecycle fade runs through a whole-window shader, so buffers and borders stay opaque under it.
    bool composited() const;
    // The event the fade binds and eases with: the pad's while the view belongs to one, the lifecycle's otherwise, or
    // the one a scratchpad restore set for the fade it is running.
    AnimationEvent event() const;
    // While windows_in owns a freshly admitted tiled view, presentation follows its final layout slot rather than the
    // client's possibly stale committed geometry. A later arrange can move its cached logical box independently.
    bool tiledOpening() const;
    // A floating window that opens with an inset scales from the box it rests in at the size its client last drew, so
    // a client that resizes itself while opening grows toward its new size instead of being squeezed into the old one.
    bool floatingOpening() const;
    wlr_fbox floatingOpeningBox() const;
    // A built-in popin, zoom, or slide open offsets the presented box inside the box the layout assigned it, until
    // the fade that drives it reaches rest.
    bool insetPending() const { return m_openingScale < 1.0 || m_openingSlide != 0; }
    bool insetActive() const {
      return (insetPending() && (tiledOpening() || fullscreenOpening() || floatingOpening())) || minimizeInsetActive();
    }
    // A minimize or restore fade also insets a floating window: its presented box collapses into the rectangle a shell
    // set for it, else toward the bottom center of its usable area, while its layout position stays where it rests.
    bool minimizeInsetActive() const;
    bool usesMinimizeTarget() const;
    float minimizeAlpha(float progress) const;
    // `box` with that inset applied, else `box` itself. Both extents are at least 1.
    wlr_fbox insetBox(const wlr_fbox& box);
    // Drop the opening inset and put the node back on its resting origin; the caller settles the presented size.
    void dropInset();
    // Fade toward the current minimized state from wherever the window is drawn; the node stays enabled until a
    // minimize lands.
    void beginMinimize();
    // Stop a minimize or restore fade at rest: hidden if minimized, otherwise fully shown in its resting box.
    void endMinimize();
    bool opening() const;
    void releaseOpening(bool completed = false, bool pointerTakeover = false);
    bool minimizeHorizontally() const { return m_minimizeHorizontally; }
    const std::array<float, 4>& minimizeEdges() const { return m_minimizeEdges; }
    const AnimatedValue& value() const { return m_fade; }
    bool builtinFade() const { return m_builtinFade; }

    // A finished restore returns the fade to the slot the window's membership chooses.
    void leaveScratchpadSlot();

    struct Step {
      bool active = false;
      // The opening reached rest on this tick.
      bool opened = false;
    };
    Step tick(double nowMsec);

  private:
    struct Opening {
      AnimationConfig::WindowsIn animation;
      bool animates = false;
    };
    // Reads the style and effect the rules select for windows_in.
    Opening resolveOpening();
    void startOpening(const AnimationConfig::WindowsIn& open);
    // Presents the box the current fade step leaves the window at.
    void presentStep();
    wlr_fbox minimizeTargetBox(wlr_fbox box, double progress);

    View& m_view;
    EffectRegistry& m_effectRegistry;

    bool m_tiledOpeningDeferred = false;
    // Inset a built-in windows_in style starts an opener at, interpolated to rest by the fade: a popin or zoom scale
    // (1.0 = none) and a slide offset in logical pixels (0 = none).
    double m_openingScale = 1.0;
    int m_openingSlide = 0;
    // m_fade is driving a minimize or its restore rather than an opening.
    bool m_minimizing = false;
    // Where that fade collapses to; resolved once when it starts, so a panel moving meanwhile cannot make it jump.
    std::optional<wlr_box> m_minimizeTarget;
    bool m_minimizeHorizontally = false;
    // The two end spans in the current presentation box, transposed for horizontal motion.
    std::array<float, 4> m_minimizeEdges{};
    AnimatedValue m_fade;
    bool m_custom = false;
    // The resolved windows_in style is "slide": per-buffer alpha instead of the whole-window fade shader.
    bool m_slide = false;
    // The built-in windows_in fade shader composites this window's open (resolved style != "slide", no custom effect).
    bool m_builtinFade = false;
    // True while a scratchpad restore fade runs, so the fade keeps the scratchpad event after membership is cleared.
    bool m_scratchpadRestore = false;
  };

} // namespace umbriel
