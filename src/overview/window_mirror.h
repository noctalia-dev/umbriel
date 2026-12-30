#pragma once

#include "overview/surface_mirror.h"
#include "scene/chrome_frame.h"

#include <functional>
#include <memory>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_buffer;
struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  class SurfaceColors;
  class View;
  struct PreviewProjection;

  // The scene buffer that shows `surface` somewhere under `node`, or null.
  wlr_scene_buffer* sceneBufferFor(wlr_scene_node* node, wlr_surface* surface);
  // Samples `mirror` like the pixels `source` covers on the desktop, so a preview at rest matches the real window.
  void
  setDesktopSamplingReference(wlr_scene_buffer* mirror, wlr_scene_buffer* source, const PreviewProjection& projection);
  // Shows a node laid out in the integer `box` at the fractional `presented` box.
  void presentPreviewNode(wlr_scene_node* node, const wlr_box& box, const wlr_fbox& presented);

  // Live copies of every surface of one window and of the dialogs attached to it, scaled into a preview.
  class WindowMirror {
  public:
    struct Surface {
      WindowMirror* owner = nullptr;
      // The window whose surface tree holds `surface`: the mirrored one, or a dialog attached to it.
      View* view = nullptr;
      wlr_surface* surface = nullptr;
      wlr_scene_buffer* sourceBuffer = nullptr;
      // Copies under the mirror's tree and, when it has one, its miniature tree. Owned by `mirror`.
      wlr_scene_buffer* buffer = nullptr;
      wlr_scene_buffer* miniBuffer = nullptr;
      std::unique_ptr<SurfaceMirror> mirror;
      int sx = 0;
      int sy = 0;
      bool isRoot = false;
      // Whether the latest walk of the window reached `surface`. A surface that left the tree keeps its entry until
      // destroyed, and `sourceBuffer` may already be freed with its subsurface role.
      bool inTree = true;
    };

    // `committed` runs on every surface commit, before any copy changed: call sync() and lay out again.
    // Both trees outlive the mirror; `miniTree` may be null.
    WindowMirror(
        const SurfaceColors& colors, View& view, wlr_scene_tree* tree, wlr_scene_tree* miniTree,
        std::function<void()> committed
    );
    WindowMirror(const WindowMirror&) = delete;
    WindowMirror& operator=(const WindowMirror&) = delete;

    const std::vector<std::unique_ptr<Surface>>& surfaces() const { return m_surfaces; }
    // Picks up new surfaces and the committed content of the known ones.
    void sync();
    // Drops the dialogs' copies and mirrors the dialogs attached now.
    void rebuildDialogs();

    struct Layout {
      // The committed content box within the window, shown across `width` by `height`.
      wlr_box geometry{};
      int width = 0;
      int height = 0;
      ChromeFrame frame{}; // NOLINT(readability-redundant-member-init)
      int cornerRadius = 0;
      bool bordered = false;
      float opacity = 1.0F;
    };
    // Places every copy. Returns the root surface when it shows, null otherwise.
    const Surface* layout(const PreviewProjection& projection, const Layout& layout);

  private:
    // One walk over the surfaces of `view`, offset from the mirrored window's root surface.
    struct Walk {
      WindowMirror* self = nullptr;
      View* view = nullptr;
      int dx = 0;
      int dy = 0;
    };
    static void onCommit(void* data);
    static void onDestroy(void* data);
    static void visit(wlr_surface* surface, int sx, int sy, void* data);
    void add(wlr_surface* surface, int sx, int sy, View& view);
    void syncBuffer(const Surface& entry) const;

    const SurfaceColors& m_colors;
    View& m_view;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_miniTree = nullptr;
    std::function<void()> m_committed;
    std::vector<std::unique_ptr<Surface>> m_surfaces;
  };

} // namespace umbriel
