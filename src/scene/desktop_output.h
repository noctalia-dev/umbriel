#pragma once

#include "core/dirty.h"
#include "core/output_identity.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_output;
struct wlr_scene;
struct wlr_scene_optimized_blur;
struct wlr_scene_output;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  class AnimationClock;
  class DesktopOutputs;
  class OutputEffects;
  class SceneRoots;
  class SessionState;
  struct SceneContext;

  // One output as the desktop sees it: its place in the layout, the scene trees its content hangs under, and what has
  // gone stale on it. Output adds the backend side: modes, color and frame commits.
  class DesktopOutput {
  public:
    static constexpr uint32_t kLayerCount = 4;

    // What the desktop asks of the output's frames and color.
    struct Hooks {
      std::function<void()> fullFrame;
      // The colors a window presents changed, which automatic HDR follows.
      std::function<void()> colorChanged;
      // Fullscreen state, visibility or membership changed, which HDR and adaptive sync follow.
      std::function<void()> presentationChanged;
      // The shell's top layer went back below the scratchpads.
      std::function<void()> topLayerSettled;
      std::function<void()> arrangeLayers;
      std::function<bool()> framesAllowed;
      std::function<bool()> framesStalled;
    };

    DesktopOutput(const DesktopOutput&) = delete;
    DesktopOutput& operator=(const DesktopOutput&) = delete;

    // The output behind a wlr_output, or null for one the desktop does not hold.
    static DesktopOutput* from(const wlr_output* output);

    wlr_output* wlr() const { return m_output; }
    OutputIdentity identity() const;
    wlr_scene_output* sceneOutput() const { return m_sceneOutput; }
    // An out-of-range layer maps to the top layer.
    wlr_scene_tree* layerTree(uint32_t layer) const;
    // Indexed by layer-shell layer.
    std::span<wlr_scene_tree* const> layerTrees() const { return m_layerTrees; }
    // Popups stack above regular surfaces within the same shell layer.
    wlr_scene_tree* layerPopupTree(uint32_t layer) const;
    // Clipped roots for this output's window content. Every descendant is scissored to the output's layout box, which
    // is what keeps a scrolled or animating view from rendering on, or entering, a neighbouring output. Positioned at
    // the layout origin, so root-local coordinates are layout coordinates.
    wlr_scene_tree* viewRoot() const { return m_viewRoot; }
    wlr_scene_tree* fullscreenRoot() const { return m_fullscreenRoot; }
    wlr_scene_tree* pinnedRoot() const { return m_pinnedRoot; }
    // Full logical box at the live layout origin, or the last arranged origin while temporarily removed.
    wlr_box layoutBox() const;
    wlr_box usableArea() const;

    // On the desktop, with a workspace group and windows of its own. DPMS power is independent of it: a powered-off
    // output stays in the logical layout with its workspace and windows intact.
    bool desktopEnabled() const { return m_desktopEnabled; }
    bool dpmsOff() const { return m_dpmsOff; }
    // Fullscreen stacking and top-layer keyboard priority share the same presentation state.
    bool fullscreenAboveTopLayer() const { return m_fullscreenAboveTopLayer; }
    bool topLayerAboveScratchpad() const { return m_topLayerAboveScratchpad; }
    void setTopLayerAboveScratchpad(bool above);

    // Record that something on this output became stale; flushed at the top of the next frame. Schedules that frame, so
    // recording is always enough on its own: marking work that nothing then asks for would simply never happen.
    void markDirty(Dirty what);
    // Takes what markDirty recorded.
    Dirty takeDirty();
    void markBlurBackgroundDirty();
    void scheduleFullFrame() { m_hooks.fullFrame(); }
    // Configures every layer surface and derives the usable area, without waiting for the next frame.
    void arrangeLayers() { m_hooks.arrangeLayers(); }
    // Clips the trees to the output at its layout origin: the layers to `layerArea`, which rounds up at fractional
    // scales so that a full-output layer still covers the last physical row, and the window content to `outputArea`.
    // `usable` is output-local. Returns whether the usable area changed in layout coordinates.
    [[nodiscard]] bool adoptArrangement(const wlr_box& layerArea, const wlr_box& outputArea, const wlr_box& usable);
    // A disabled output has no area. Its workspaces have been evacuated, so the stale clip it keeps has nothing under
    // it.
    void forgetUsableArea() { m_arrangedUsableArea = {}; }
    // Lifts fullscreen windows above the shell's top layer, or puts them back. Returns whether the order changed.
    [[nodiscard]] bool stackFullscreen(bool aboveTopLayer);
    // Whether the session can put frames on screen: not while it ends, or while another one holds the seat.
    bool framesAllowed() const { return m_hooks.framesAllowed(); }
    // Whether the display keeps refusing frames.
    bool framesStalled() const { return m_hooks.framesStalled(); }
    void colorChanged() { m_hooks.colorChanged(); }
    void presentationChanged() { m_hooks.presentationChanged(); }

    OutputEffects& effects() { return *m_effects; }
    const OutputEffects& effects() const { return *m_effects; }
    // The latest vblank on `clock`, or now while none is known.
    double latestVblankMsec(const AnimationClock& clock) const;

    // Tell one surface this output's scale (fractional + integer preferred buffer scale). Both wlroots calls dedup
    // internally, so re-notifying is free. Shaped as a wlr_surface_iterator_func_t so shell for_each helpers can walk a
    // whole surface tree with it; `data` is the DesktopOutput*.
    static void notifySurfaceScaleIter(wlr_surface* surface, int sx, int sy, void* data);

  protected:
    DesktopOutput(const SceneContext& scene, const SessionState& session, wlr_output* output);
    ~DesktopOutput();

    void setHooks(Hooks hooks) { m_hooks = std::move(hooks); }
    void setSceneOutput(wlr_scene_output* sceneOutput) { m_sceneOutput = sceneOutput; }
    // Puts the output on the desktop at this place, or after the ones placed automatically.
    void placeInLayout(int x, int y);
    void leaveLayout();
    // Shows the scene at the output's place in the layout.
    void bindToLayout();
    void setDesktopEnabled(bool enabled) { m_desktopEnabled = enabled; }
    void setDpmsOff(bool off) { m_dpmsOff = off; }
    // Records when the output last presented and its refresh period, 0 under adaptive sync.
    void recordPresentation(uint64_t presentNs, uint64_t refreshNs);
    void createTrees();
    // The backend is destroying the output: it leaves the desktop at once.
    void disconnect();

  private:
    static void onBackgroundUpdate(wl_listener* listener, void* data);
    static void onBackgroundPopupUpdate(wl_listener* listener, void* data);
    void placeTrees(const wlr_box& layerArea, const wlr_box& outputArea);
    void updateOptimizedBlur(const wlr_box& fullArea);

    DesktopOutputs& m_outputs;
    SceneRoots& m_roots;
    wlr_output* m_output;
    Hooks m_hooks;
    std::unique_ptr<OutputEffects> m_effects;
    wlr_scene_output* m_sceneOutput = nullptr;
    std::array<wlr_scene_tree*, kLayerCount> m_layerTrees{};
    std::array<wlr_scene_tree*, kLayerCount> m_layerPopupTrees{};
    wlr_scene_tree* m_viewRoot = nullptr;
    wlr_scene_tree* m_fullscreenRoot = nullptr;
    wlr_scene_tree* m_pinnedRoot = nullptr;
    wlr_scene_optimized_blur* m_optimizedBlur = nullptr;
    // Output-local, so layout moves take effect immediately, without waiting for the next layer arrangement.
    wlr_box m_localUsableArea{};
    wlr_box m_arrangedUsableArea{};
    int m_arrangedLayoutX = 0;
    int m_arrangedLayoutY = 0;
    Dirty m_dirty = Dirty::None;
    bool m_desktopEnabled = true;
    bool m_dpmsOff = false;
    bool m_fullscreenAboveTopLayer = false;
    bool m_topLayerAboveScratchpad = false;
    // Cadence of the last presented frame, which places this output's animation samples on its vblanks. 0 while
    // unknown, including under adaptive sync, whose refresh varies.
    uint64_t m_lastPresentNs = 0;
    uint64_t m_refreshNs = 0;
    // The background layer changing makes the blur cached from it stale.
    wl_listener m_backgroundUpdate{};
    wl_listener m_backgroundPopupUpdate{};
  };

} // namespace umbriel
