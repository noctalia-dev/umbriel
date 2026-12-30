#pragma once

#include "config/effects.h"
#include "config/window_animation_style.h"
#include "core/animatable.h"
#include "core/animated_value.h"
#include "core/close_snapshot_id.h"
#include "core/easing.h"
#include "scene/border_rect.h"
#include "scene/chrome_frame.h"
#include "scene/surface_shadow.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <wlr/util/box.h>

struct wlr_scene_blur;
struct wlr_scene_buffer;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {
  class AnimationClock;
  class DesktopOutput;
  class EffectRegistry;

  // Longest a held close snapshot stays: a safety net well past kRedrawWaitMs, released by the switch before then.
  inline constexpr double kMaxCloseHoldMs = 1000.0;

  struct CloseSnapshotOverrides {
    int durationMs = 0;
    AnimationCurve curve{.easing = Easing::EaseOutCubic};
    WindowAnimationStyle style = WindowAnimationStyle::Fade;
    double scale = 0.8;
    AnimationEvent event = AnimationEvent::WindowsOut;
    // windows_out animation preset override; nullopt keeps [animation.windows_out] effect, "" clears it.
    std::optional<std::string> effect = std::nullopt;
    // Show the captured frame unchanged, without any lifecycle, until release() or kMaxCloseHoldMs.
    bool held = false;
    // The content subtree already contains the complete card, including chrome, inside a fixed output clip.
    bool overviewCard = false;
  };

  // The frozen copy of a closing surface.
  struct CloseSnapshotCapture {
    wlr_scene_tree* tree = nullptr;
    // The subtree of copied buffers: `tree` itself for layers, the presentation tree for cards.
    wlr_scene_tree* content = nullptr;
    std::vector<BorderSnapshot> borders;
    // A positive box supplies the captured dimensions for close styles that shrink the snapshot.
    wlr_box box{};
    ShadowSnapshot shadow{};
    ChromeFrame frame{};
  };

  // A fading copy of a closed window's scene tree. Owns that tree and destroys it once the fade completes.
  class CloseSnapshot : public Animatable {
  public:
    CloseSnapshot(
        AnimationClock& clock, EffectRegistry& effects, CloseSnapshotId id, DesktopOutput* output,
        CloseSnapshotCapture capture, CloseSnapshotOverrides overrides
    );
    ~CloseSnapshot() override;

    CloseSnapshotId id() const { return m_id; }
    // True while the captured frame is shown unchanged until release() or kMaxCloseHoldMs.
    bool held() const { return m_held; }
    void release() { m_held = false; }
    // Place the captured box at a canvas origin in output-root coordinates, or hide it while its workspace is not
    // showing.
    // Fractional offsets adjust the frozen presentation relative to capture time.
    void
    present(int canvasX, int canvasY, bool visible, double fractionalOffsetX = 0.0, double fractionalOffsetY = 0.0);
    // Fold the owner's fade into this snapshot's opacity, without touching its own timeline.
    void setPadFade(float fade);
    // The owner's fade at capture time, which the captured nodes already carry.
    void setFadeReference(float reference);
    // Reparent the snapshot and its shadow under `parent`, keeping their content above the shadow.
    void reparent(wlr_scene_tree* parent);

    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override { return m_held || m_alpha.animating() || m_slide.animating(); }
    bool animatesOn(const DesktopOutput* output) const override { return m_output == output; }
    DesktopOutput* windowCloseOutput() const {
      return m_event == AnimationEvent::WindowsOut && !m_held ? m_output : nullptr;
    }

  private:
    void applyPresentation();
    void applyShrink(int width, int height);
    // Push lifecycle alpha times the owner's fade into every captured node.
    void applyOpacity();
    // Recompute the owner's multiplier and push it, unless the snapshot is held as captured.
    void applyFade();

    AnimationClock& m_clock;
    EffectRegistry& m_effects;
    CloseSnapshotId m_id = kInvalidCloseSnapshot;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_content = nullptr;
    DesktopOutput* m_output = nullptr;
    AnimatedValue m_alpha;
    AnimationEvent m_event = AnimationEvent::WindowsOut;
    std::optional<std::string> m_effect;
    // The built-in fade composites this snapshot's lifecycle; slide, layer surfaces, and a master-off animation fade
    // per-buffer.
    bool m_builtinFade = false;
    // Slide style: vertical offset of the whole snapshot, 0 to 80.
    AnimatedValue m_slide;
    bool m_overviewCard = false;
    wlr_box m_captured{};
    int m_canvasX = 0;
    int m_canvasY = 0;
    // Frozen node-local correction: x/y translation and width/height scale.
    wlr_fbox m_capturedPresentation{0, 0, 1, 1};
    wlr_fbox m_capturedShadowPresentation{0, 0, 1, 1};
    double m_fractionalOffsetX = 0.0;
    double m_fractionalOffsetY = 0.0;
    bool m_visible = true;
    // A snapshot under the output's background layer is part of the shared blur input until its final frame.
    bool m_blurBackground = false;
    // popin/zoom end scale; 1.0 = no shrink.
    double m_shrinkTo = 1.0;
    // Each copied buffer with its captured opacity, position and size relative to the content tree.
    struct Buffer {
      wlr_scene_buffer* node = nullptr;
      float baseOpacity = 1.0F;
      int x = 0;
      int y = 0;
      int width = 0;
      int height = 0;
    };
    std::vector<Buffer> m_buffers;
    struct Rect {
      wlr_scene_rect* node = nullptr;
      std::array<float, 4> color{};
      wlr_box box{};
      std::array<int, 4> radii{};
    };
    std::vector<Rect> m_rects;
    struct Blur {
      wlr_scene_blur* node = nullptr;
      float baseAlpha = 1.0F;
      wlr_box box{};
      std::array<int, 4> radii{};
    };
    std::vector<Blur> m_blurs;
    // The chrome the window shared its frame with when captured.
    ChromeFrame m_frame;
    // A held snapshot stays as captured until released, or until kMaxCloseHoldMs after its first tick.
    bool m_held = false;
    std::optional<double> m_heldSinceMsec;
    std::vector<BorderSnapshot> m_borders;
    ShadowSnapshot m_shadow;
    bool m_retainedPersistent = false;
    bool m_retainedInPlace = false;
    bool m_retainedLight = false;
    int m_shadowWidth = 0;
    int m_shadowHeight = 0;
    wlr_box m_shadowHole{};
    // The owner's fade (a scratchpad backdrop) as last reported, and the fade its capture already carries. Their
    // ratio is the multiplier the capture needs to follow the owner without attenuating it twice.
    std::optional<float> m_padFade;
    float m_fadeReference = 1.0F;
    float m_fadeMultiplier = 1.0F;
  };

  // Owns every close snapshot from capture until its fade ends. Owners keep ids, since a snapshot can be reaped before
  // they let go of it.
  class CloseSnapshots {
  public:
    // `windowClosed` hears of each window whose fade on an output finished.
    CloseSnapshots(AnimationClock& clock, EffectRegistry& effects, std::function<void(DesktopOutput&)> windowClosed);
    ~CloseSnapshots();

    CloseSnapshots(const CloseSnapshots&) = delete;
    CloseSnapshots& operator=(const CloseSnapshots&) = delete;

    // Takes over the captured trees. Destroys them at once and returns kInvalidCloseSnapshot when there is nothing to
    // animate.
    [[nodiscard]] CloseSnapshotId
    add(DesktopOutput* output, CloseSnapshotCapture capture, CloseSnapshotOverrides overrides);
    // Null once the snapshot has been reaped.
    CloseSnapshot* find(CloseSnapshotId id) const;
    // Whether a window is closing on `output`.
    bool windowClosingOn(const DesktopOutput* output) const;
    // Destroys finished fades and released holds. Only after every animation owner has ticked.
    void reap();
    // Destroys the snapshots on an output that is going away.
    void drop(const DesktopOutput& output);
    void clear();

  private:
    AnimationClock& m_clock;
    EffectRegistry& m_effects;
    std::function<void(DesktopOutput&)> m_windowClosed;
    CloseSnapshotId m_nextId = 1;
    // unique_ptr because the animation clock holds raw pointers to these.
    std::vector<std::unique_ptr<CloseSnapshot>> m_snapshots;
  };

} // namespace umbriel
