#pragma once

#include <functional>
#include <list>
#include <memory>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  class DesktopOutput;
  class LayerSurfaces;
  class SurfaceColors;
  class SurfaceMirror;

  // The background- and bottom-layer surfaces of one output, copied into every workspace preview on it. The real bottom
  // layer is hidden while the filmstrip is up, so the copies are the only place its surfaces are sampled.
  class DesktopMirrors {
  public:
    struct Source {
      DesktopMirrors* owner = nullptr;
      wlr_surface* surface = nullptr;
      // The layer surface's own scene tree, re-resolved on every refresh: the source of the copies' geometry and color.
      wlr_scene_tree* tree = nullptr;
      std::unique_ptr<SurfaceMirror> mirror;

      // The surface's box on its output, or an empty one while it is hidden.
      wlr_box box() const;
      // The live scene buffer the surface draws through, or null.
      wlr_scene_buffer* buffer() const;
    };
    struct Copy {
      const Source* source = nullptr;
      wlr_scene_buffer* buffer = nullptr;
    };
    // One preview's copies, in stack order.
    struct Viewport {
      wlr_scene_tree* parent = nullptr;
      std::vector<Copy> copies;
    };

    // `committed` runs when a mirrored surface committed and its copies need placing again.
    DesktopMirrors(
        const DesktopOutput& output, const LayerSurfaces& layers, const SurfaceColors& colors,
        std::function<void()> committed
    );
    ~DesktopMirrors();
    DesktopMirrors(const DesktopMirrors&) = delete;
    DesktopMirrors& operator=(const DesktopMirrors&) = delete;

    // Copies the stack under `parent`, above what it already holds, until close(). The nodes may go with `parent`.
    Viewport& open(wlr_scene_tree* parent);
    void close(const Viewport& viewport);
    // Re-resolves the stack, copying it again into every viewport when its surfaces changed.
    void refresh();

  private:
    // Resolved stack entry, ordered bottom to top.
    struct Entry {
      wlr_surface* surface = nullptr;
      wlr_scene_tree* tree = nullptr;
    };
    static void onCommit(void* data);
    static void onDestroy(void* data);
    std::vector<Entry> resolve() const;
    void fill(Viewport& viewport) const;
    void sync(const Source& source) const;

    const DesktopOutput& m_output;
    const LayerSurfaces& m_layers;
    const SurfaceColors& m_colors;
    std::function<void()> m_committed;
    std::vector<std::unique_ptr<Source>> m_sources;
    std::list<Viewport> m_viewports;
  };

} // namespace umbriel
