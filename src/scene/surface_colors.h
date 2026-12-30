#pragma once

#include <functional>
#include <memory>
#include <unordered_map>
#include <wayland-server-core.h>

struct wlr_scene;
struct wlr_scene_buffer;
struct wlr_scene_surface_color_state;
struct wlr_surface;

namespace umbriel {

  struct ColorDescription;

  // The color description each surface has committed, and how scenes show it.
  class SurfaceColors {
  public:
    // `changed` hears about a surface whose description changed, was withdrawn, or was mapped or unmapped with one.
    explicit SurfaceColors(std::function<void(wlr_surface*)> changed);
    ~SurfaceColors();

    SurfaceColors(const SurfaceColors&) = delete;
    SurfaceColors& operator=(const SurfaceColors&) = delete;

    // Register before adding surfaces. Scene destruction removes the registration.
    [[nodiscard]] bool registerScene(wlr_scene* scene);

    // Makes the color state of `surface` part of its commits until release() or its destruction. False when out of
    // memory. The surface must not be tracked yet.
    [[nodiscard]] bool track(wlr_surface* surface);
    bool tracks(wlr_surface* surface) const { return m_surfaces.contains(surface); }
    // Set or clear the description the next commit applies. The surface must be tracked.
    void stage(wlr_surface* surface, const ColorDescription& description);
    void unstage(wlr_surface* surface);
    // Withdraws the description at once, without waiting for a commit.
    void release(wlr_surface* surface);

    // The surface's whole committed description: its protocol data plus the
    // custom primaries and ICC payload the bare data cannot carry.
    const ColorDescription* description(wlr_surface* surface) const;
    // The first description in the surface tree, subsurfaces included, that requests an HDR output.
    const ColorDescription* hdrDescription(wlr_surface* root) const;
    // For raw scene-buffer copies (overview cards, mirrors, snapshots), which sit outside the surface resolver.
    void apply(wlr_surface* surface, wlr_scene_buffer* buffer) const;

  private:
    struct Surface;
    struct Scene;
    static void onSceneDestroy(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onSurfaceDestroy(wl_listener* listener, void* data);
    static void resolve(wlr_surface* surface, wlr_scene_surface_color_state* state, void* data);
    void unregisterScene(wlr_scene* scene);
    void untrack(wlr_surface* surface);

    std::function<void(wlr_surface*)> m_changed;
    std::unordered_map<wlr_surface*, std::unique_ptr<Surface>> m_surfaces;
    std::unordered_map<wlr_scene*, std::unique_ptr<Scene>> m_scenes;
  };

} // namespace umbriel
