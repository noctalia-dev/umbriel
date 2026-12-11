#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  class ColorManager;

  // Who owns a mirror and hears about its surface. `commit` runs on every surface commit, before any copy changed:
  // the owner calls sync() and re-lays out. `destroy` runs once when the surface is destroyed, after the mirror has
  // stopped listening to it; the owner may delete the mirror from inside it.
  struct SurfaceMirrorOwner {
    void (*commit)(void* owner) = nullptr;
    void (*destroy)(void* owner) = nullptr;
    void* owner = nullptr;
  };

  // Passive scene-buffer copies of one client surface while the overview hides the real one. Every copy shows the
  // surface's committed buffer and paces the client from the frames it is sampled in: presentation feedback,
  // explicit-sync release points, and frame callbacks. Callers own all copy geometry (position, size, crop, opacity,
  // corners); the mirror owns content and pacing.
  class SurfaceMirror {
  public:
    SurfaceMirror(wlr_surface* surface, SurfaceMirrorOwner owner);
    // Destroys every remaining copy's scene node.
    ~SurfaceMirror();
    SurfaceMirror(const SurfaceMirror&) = delete;
    SurfaceMirror& operator=(const SurfaceMirror&) = delete;

    wlr_surface* surface() const { return m_surface; }
    // A new copy under `parent`, or null when the scene cannot allocate one. The copy is bilinear, continuously
    // sampled, and rejects input. Its content stays empty until the next sync(). A copy whose node the scene destroys
    // (its parent tree went) drops out of the mirror by itself.
    wlr_scene_buffer* addCopy(wlr_scene_tree* parent);
    // Pushes the committed buffer (with damage and the syncobj acquire point), the buffer source box, and the
    // transform into every copy. With `live`, also copies `live`'s color state. Then it applies the committed color
    // description through `colorManager` when non-null.
    void sync(wlr_scene_buffer* live, ColorManager* colorManager) const;

  private:
    struct Copy {
      SurfaceMirror* mirror = nullptr;
      wlr_scene_buffer* buffer = nullptr;
      wl_listener outputSample{};
      wl_listener frameDone{};
      wl_listener nodeDestroy{};
    };
    static void onCommit(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onCopyOutputSample(wl_listener* listener, void* data);
    static void onCopyFrameDone(wl_listener* listener, void* data);
    static void onCopyNodeDestroy(wl_listener* listener, void* data);
    static void releaseCopy(Copy& copy);

    wlr_surface* m_surface = nullptr;
    SurfaceMirrorOwner m_owner;
    bool m_listening = true;
    wl_listener m_commit{};
    wl_listener m_destroy{};
    std::vector<std::unique_ptr<Copy>> m_copies;
  };

} // namespace umbriel
