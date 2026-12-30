#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct wlr_scene;
struct wlr_scene_tree;

namespace umbriel {

  // The root trees of the scene graph, bottom to top. They set the global z-order; outputs, workspaces and windows hang
  // their own trees under them.
  enum class SceneRoot : uint8_t {
    ShellBackground,
    OverviewBlur, // overview wallpaper blur: above the background so bottom-layer surfaces stay sharp
    ShellBottom,
    Windows,
    Scratchpads,
    ScratchpadChrome, // an output's top layer, lifted above a scratchpad shown over fullscreen
    Overview,         // overview cards, while the window roots are disabled
    Drag,             // dragged windows and the insert hint; outside the per-output clips so a drag can span outputs
    DragIcon,         // wl_data_device drag icons
    ShellTop,
    Fullscreen,
    Pinned,
    XwaylandUnmanaged, // override-redirect X11 windows: menus, tooltips, drag icons
    ShellOverlay,
    InputMethodPopups,
    Overlays, // the compositor's own overlays: config banner, cheatsheet, confirmation dialog
    Lock,
  };

  // Owns the root trees and every change to their order. Callers decide when to lift a root; the invariants of how it
  // moves live here.
  class SceneRoots {
  public:
    explicit SceneRoots(wlr_scene* scene);

    SceneRoots(const SceneRoots&) = delete;
    SceneRoots& operator=(const SceneRoots&) = delete;

    wlr_scene* scene() const { return m_scene; }
    wlr_scene_tree* tree(SceneRoot root) const { return m_trees[static_cast<size_t>(root)]; }
    // The root for a layer-shell layer; an out-of-range layer maps to the top layer.
    wlr_scene_tree* shellLayer(uint32_t layer) const;
    void setEnabled(SceneRoot root, bool enabled) const;

    // A dragged window must stay above the root it was lifted from (a scratchpad over fullscreen, a pinned window, a
    // raised floating layer).
    void liftDragAbove(SceneRoot root) const;
    // Back to its resting place, directly below drag icons.
    void settleDrag() const;
    // Pinned content always orders above fullscreen; only its content hangs under the outputs' clipped roots.
    void liftPinnedAboveFullscreen() const;
    // Scratchpads sit above windows, or above fullscreen while a shown pad would otherwise be hidden behind it.
    // Anchoring to the root below keeps a drag root lifted above the pads there.
    void placeScratchpads(bool overFullscreen) const;
    // While the overview opens, hidden pads fade out above it rather than under its previews.
    void liftScratchpadsAboveOverview() const;
    void raiseLock() const;
    // Creates the border light root above drag icons, or destroys it and unregisters it from the scene.
    void setEffectLight(bool present);

  private:
    wlr_scene* m_scene;
    std::array<wlr_scene_tree*, static_cast<size_t>(SceneRoot::Lock) + 1> m_trees{};
    wlr_scene_tree* m_effectLight = nullptr;
  };

} // namespace umbriel
