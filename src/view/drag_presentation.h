#pragma once

#include "view/drag_physics.h"

#include <array>
#include <cstdint>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_tree;

namespace umbriel {

  class AnimationClock;
  class DesktopOutput;
  class EffectRegistry;
  class PointerHold;
  class SceneRoots;
  class View;

  // What a pointer grab does to a window's looks: the sheet that lags behind the pointer, the drag tree it is lifted
  // into, the way home after the release, and the drag opacity. Where a drop lands is not decided here.
  class DragPresentation {
  public:
    DragPresentation(
        View& view, SceneRoots& roots, AnimationClock& clock, EffectRegistry& effects, const PointerHold& hold
    );

    DragPresentation(const DragPresentation&) = delete;
    DragPresentation& operator=(const DragPresentation&) = delete;

    // Cursor owns when a drag starts and ends; this class owns the scene invariants
    // for the temporary global presentation and its resting presentation.
    void enter(bool preservePendingSize = false);
    void setHintVisible(bool visible);
    void restoreHome();
    // Drag physics follows the pointer grab: the grabbed point in frame-local coordinates, then pointer deltas. The
    // sheet keeps settling after the release. False when the sheet did not take the grab (physics off, or nothing
    // drawn); the drag then makes none of the calls below.
    [[nodiscard]] bool beginPhysics(double localX, double localY);
    void beginResizePhysics(uint32_t edges);
    // The grabbed point moved within the frame (a retarget resized the window under the pointer).
    void setGrab(double localX, double localY);
    void move(double dx, double dy);
    void endPhysics();
    // The release's say over where the view rests: the window closes when the
    // release handler ends, flush lands the wait immediately.
    void closeReleaseWindow();
    void flushRehome();
    void endResizePhysics();
    // True while the physics sheet is displaced from its resting box: grabbed,
    // or still settling after the release.
    bool displaced() const;
    // True while the drag tree actively presents this view: held by the cursor,
    // or still displaced after the release. Resting under the drag tree once the
    // spring settles is not presentation.
    bool presented() const;
    bool enabled() const;
    void reset();
    void resetResizePhysics();
    // Refits the sheet to the content tree's drawn bounds when they changed, or when the grab moved.
    void fit(bool grabMoved);
    // Refits an active resize sheet and feeds the committed size change since the previous step.
    void stepResizePhysics();
    // The drag slot's expand: the sheet's displacement bound plus a filtering margin.
    int expand() const;
    // True when the drag slot's drawn box reaches `output`.
    bool drawsOn(const DesktopOutput* output) const;
    // Ends a resize grab's hold on the sheet, which goes on to settle.
    void releaseResize();
    // Waits for the sheet to settle before the frame goes back under `parent`.
    void deferRehome(wlr_scene_tree* parent);
    void cancelRehome();
    // True while a release decides where the window rests, so its reparents wait too.
    bool releaseRehomeArmed() const { return m_releaseRehomeArmed; }
    // Advances the sheet. True while it moves.
    bool tick(double nowMsec);
    // Puts the sheet's shape in the drag slot of the content tree, or clears it.
    void syncSlot();
    // The content tree's slots were cleared as a whole.
    void slotCleared();
    const DragPhysics& physics() const { return m_physics; }
    wlr_scene_tree* pendingHomeParent() const { return m_pendingHomeParent; }
    float opacity() const { return m_opacity; }
    bool blurLive() const { return m_blurLive; }

  private:
    enum class Mode : uint8_t { None, Drag, Resize };
    struct Fit {
      wlr_box bounds;
      std::array<float, 2> grab;
    };

    void bindSlot();
    DragPhysics::Tuning tuning() const;
    void wake(bool wasActive);
    // The content tree's drawn bounds; empty when the tree draws nothing.
    std::optional<wlr_box> drawnBounds() const;
    // The content tree's drawn bounds and the grab as fractions of them; empty when the tree draws nothing.
    std::optional<Fit> currentFit() const;

    View& m_view;
    SceneRoots& m_roots;
    AnimationClock& m_clock;
    EffectRegistry& m_effectRegistry;
    const PointerHold& m_hold;

    DragPhysics m_physics;
    double m_physicsMsec = 0; // animation clock at the sheet's last tick
    // The resting re-home requested while the released sheet was still
    // displaced (SceneStacking::setParent defers it); applied when the spring settles.
    wlr_scene_tree* m_pendingHomeParent = nullptr;
    // Armed for one release flow: SceneStacking::setParent absorbs the reparents the
    // release issues until closeReleaseWindow() ends the flow.
    bool m_releaseRehomeArmed = false;
    // The frame-local grab and the content tree's drawn bounds the sheet was last fitted to.
    double m_grabX = 0;
    double m_grabY = 0;
    wlr_box m_bounds{};
    // Non-zero while an interactive floating resize feeds committed size steps to the sheet.
    DragPhysics::ResizeAxes m_resizeAxes{};
    // Originating mode of the current sheet; held until the sheet settles or resets.
    Mode m_mode = Mode::None;
    bool m_slotBound = false; // the content tree carries the drag slot
    float m_opacity = 1.0F;
    bool m_blurLive = false;
  };

} // namespace umbriel
