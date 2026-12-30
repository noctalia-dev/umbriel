#include "overview/window_mirror.h"

#include "core/log.h"
#include "overview/preview_geometry.h"
#include "scene/border_ring.h"
#include "scene/surface_colors.h"
#include "scene/surface_shape.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <utility>

extern "C" {
#include <wlr/util/transform.h>
}

namespace umbriel {

  namespace {
    constexpr Logger kLog("overview");

    void surfaceSize(wlr_scene_buffer* source, const wlr_surface* surface, int* width, int* height) {
      if (wlr_scene_surface* sceneSurface = source != nullptr ? wlr_scene_surface_try_from_buffer(source) : nullptr) {
        wlr_scene_surface_get_size(sceneSurface, width, height);
        return;
      }
      *width = surface->current.width;
      *height = surface->current.height;
    }

  } // namespace

  wlr_scene_buffer* sceneBufferFor(wlr_scene_node* node, wlr_surface* surface) {
    if (node->type == WLR_SCENE_NODE_BUFFER) {
      wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
      wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
      return sceneSurface != nullptr && sceneSurface->surface == surface ? buffer : nullptr;
    }
    if (node->type != WLR_SCENE_NODE_TREE) {
      return nullptr;
    }
    wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
    wlr_scene_node* child = nullptr;
    wl_list_for_each(child, &tree->children, link) {
      if (wlr_scene_buffer* buffer = sceneBufferFor(child, surface)) {
        return buffer;
      }
    }
    return nullptr;
  }

  void
  setDesktopSamplingReference(wlr_scene_buffer* mirror, wlr_scene_buffer* source, const PreviewProjection& projection) {
    const wlr_box& outputBox = projection.outputBox;
    const double scale = projection.outputScale;
    if (source == nullptr) {
      wlr_scene_buffer_set_sampling_reference_size(mirror, 0, 0);
      return;
    }
    wlr_box logical{};
    wlr_scene_node_coords(&source->node, &logical.x, &logical.y);
    if (source->dst_width > 0 && source->dst_height > 0) {
      logical.width = source->dst_width;
      logical.height = source->dst_height;
    } else {
      if (source->buffer == nullptr) {
        wlr_scene_buffer_set_sampling_reference_size(mirror, 0, 0);
        return;
      }
      logical.width = source->buffer->width;
      logical.height = source->buffer->height;
      wlr_output_transform_coords(source->transform, &logical.width, &logical.height);
    }
    wlr_fbox presented{};
    wlr_scene_node_get_presentation_box(&source->node, &logical, &presented);
    const auto edge = [scale](double value, int origin, int extent, int pixels) {
      return value == origin + extent ? static_cast<double>(pixels) : std::round((value - origin) * scale);
    };
    const double left = std::round((presented.x - outputBox.x) * scale);
    const double top = std::round((presented.y - outputBox.y) * scale);
    const double right = edge(presented.x + presented.width, outputBox.x, outputBox.width, projection.outputPixelWidth);
    const double bottom =
        edge(presented.y + presented.height, outputBox.y, outputBox.height, projection.outputPixelHeight);
    int width = std::max(0, static_cast<int>(right - left));
    int height = std::max(0, static_cast<int>(bottom - top));
    wlr_output_transform_coords(source->transform, &width, &height);
    wlr_scene_buffer_set_sampling_reference_size(mirror, width, height);
  }

  void presentPreviewNode(wlr_scene_node* node, const wlr_box& box, const wlr_fbox& presented) {
    if (!wlr_scene_node_set_fractional_transform(
            node, presented.x - box.x, presented.y - box.y, presented.width / box.width, presented.height / box.height
        )) {
      kLog.error("failed to store fractional overview presentation");
    }
  }

  WindowMirror::WindowMirror(
      const SurfaceColors& colors, View& view, wlr_scene_tree* tree, wlr_scene_tree* miniTree,
      std::function<void()> committed
  )
      : m_colors(colors), m_view(view), m_tree(tree), m_miniTree(miniTree), m_committed(std::move(committed)) {
    sync();
  }

  void WindowMirror::syncBuffer(const Surface& entry) const {
    // Protocol-derived display properties (alpha-modifier, color management) are clip-independent, so the view's
    // scene buffer is a safe color source. layout() then re-crops the root surface and re-scales every entry.
    entry.mirror->sync(entry.sourceBuffer, m_colors);
    int width = 0;
    int height = 0;
    surfaceSize(entry.sourceBuffer, entry.surface, &width, &height);
    wlr_scene_buffer_set_dest_size(entry.buffer, width, height);
    wlr_scene_buffer_set_opaque_region(entry.buffer, &entry.surface->opaque_region);
    if (const wlr_scene_buffer* source = entry.sourceBuffer) {
      wlr_scene_buffer_set_opacity(entry.buffer, source->opacity);
    }
  }

  void WindowMirror::sync() {
    for (const auto& entry : m_surfaces) {
      entry->inTree = false;
    }
    wlr_surface* root = m_view.rootSurface();
    if (root == nullptr) {
      return;
    }
    Walk own{.self = this, .view = &m_view};
    wlr_surface_for_each_surface(root, visit, &own);
    if (m_view.attachments().empty()) {
      return;
    }
    // A dialog hangs in the window's frame, so the scene holds both at their real offset.
    wlr_scene_buffer* rootBuffer = sceneBufferFor(&m_view.sceneTree()->node, root);
    if (rootBuffer == nullptr) {
      return;
    }
    int rootX = 0;
    int rootY = 0;
    wlr_scene_node_coords(&rootBuffer->node, &rootX, &rootY);
    const auto walk = [&](const auto& self, const View* parent) -> void {
      for (View* dialog : parent->attachments()) {
        wlr_surface* surface = dialog->rootSurface();
        wlr_scene_buffer* buffer = surface != nullptr ? sceneBufferFor(&dialog->sceneTree()->node, surface) : nullptr;
        if (buffer != nullptr) {
          int x = 0;
          int y = 0;
          wlr_scene_node_coords(&buffer->node, &x, &y);
          Walk offset{.self = this, .view = dialog, .dx = x - rootX, .dy = y - rootY};
          wlr_surface_for_each_surface(surface, visit, &offset);
        }
        self(self, dialog);
      }
    };
    walk(walk, &m_view);
  }

  void WindowMirror::add(wlr_surface* surface, int sx, int sy, View& view) {
    wlr_scene_buffer* source = sceneBufferFor(&view.sceneTree()->node, surface);
    if (source == nullptr) {
      return;
    }
    auto entry = std::make_unique<Surface>();
    entry->owner = this;
    entry->view = &view;
    entry->surface = surface;
    entry->sourceBuffer = source;
    entry->sx = sx;
    entry->sy = sy;
    entry->isRoot = surface == m_view.rootSurface();
    entry->mirror = std::make_unique<SurfaceMirror>(surface, SurfaceMirrorOwner{onCommit, onDestroy, entry.get()});
    entry->buffer = entry->mirror->addCopy(m_tree);
    if (entry->buffer == nullptr) {
      return;
    }
    if (m_miniTree != nullptr) {
      entry->miniBuffer = entry->mirror->addCopy(m_miniTree);
    }
    syncBuffer(*entry);
    m_surfaces.push_back(std::move(entry));
  }

  void WindowMirror::visit(wlr_surface* surface, int sx, int sy, void* data) {
    const auto& walk = *static_cast<const Walk*>(data);
    auto& surfaces = walk.self->m_surfaces;
    const auto it = std::ranges::find(surfaces, surface, [](const auto& entry) { return entry->surface; });
    if (it == surfaces.end()) {
      walk.self->add(surface, sx + walk.dx, sy + walk.dy, *walk.view);
      return;
    }
    // A surface given a new subsurface role has a new scene node; the old one went with the old role.
    Surface& entry = **it;
    entry.sourceBuffer = sceneBufferFor(&walk.view->sceneTree()->node, surface);
    if (entry.sourceBuffer == nullptr) {
      return;
    }
    entry.inTree = true;
    entry.sx = sx + walk.dx;
    entry.sy = sy + walk.dy;
    walk.self->syncBuffer(entry);
  }

  void WindowMirror::rebuildDialogs() {
    // Erasing an entry destroys its mirror and copies.
    std::erase_if(m_surfaces, [this](const auto& entry) { return entry->view != &m_view; });
    sync();
  }

  void WindowMirror::onCommit(void* data) { static_cast<Surface*>(data)->owner->m_committed(); }

  void WindowMirror::onDestroy(void* data) {
    auto* entry = static_cast<Surface*>(data);
    // Deletes the entry's mirror, and with it the copies.
    std::erase_if(entry->owner->m_surfaces, [entry](const auto& candidate) { return candidate.get() == entry; });
  }

  const WindowMirror::Surface* WindowMirror::layout(const PreviewProjection& projection, const Layout& layout) {
    const wlr_box& geometry = layout.geometry;
    // Every subsurface rounds against the same content box.
    const FrameExtension wrapped = layout.frame.borderExtension();
    const auto roundToBox = [&](wlr_scene_buffer* buffer) {
      const wlr_box cornerBox{
          -buffer->node.x - wrapped.left,
          -buffer->node.y - wrapped.top,
          layout.width + wrapped.left + wrapped.right,
          layout.height + wrapped.top + wrapped.bottom,
      };
      wlr_scene_buffer_set_corner_radii(buffer, borderCorners(layout.cornerRadius, layout.frame));
      wlr_scene_buffer_set_corner_box(buffer, layout.cornerRadius > 0 || layout.bordered ? &cornerBox : nullptr);
    };
    const double fx = static_cast<double>(layout.width) / geometry.width;
    const double fy = static_cast<double>(layout.height) / geometry.height;
    const Surface* root = nullptr;
    for (const auto& entry : m_surfaces) {
      wlr_surface* surface = entry->surface;
      if (entry->buffer == nullptr) {
        continue;
      }
      // A client retires a subsurface with a null buffer, or by destroying its subsurface role. Either drops the
      // surface out of the commit walk; skipping its mirror would leave the last frame at the zoom it was laid out at.
      // A destroyed role emits no commit, so `mapped` catches it before the next walk does.
      if (!entry->inTree || !surface->mapped || surface->current.width <= 0 || surface->current.height <= 0) {
        wlr_scene_node_set_enabled(&entry->buffer->node, false);
        continue;
      }
      const float surfaceOpacity =
          entry->sourceBuffer != nullptr ? entry->sourceBuffer->opacity * layout.opacity : layout.opacity;
      setDesktopSamplingReference(entry->buffer, entry->sourceBuffer, projection);
      wlr_scene_buffer_set_opacity(entry->buffer, surfaceOpacity);
      const pixman_region32_t* shape = entry->view->surfaceShape(surface);
      int width = 0;
      int height = 0;
      surfaceSize(entry->sourceBuffer, surface, &width, &height);
      if (!entry->isRoot) {
        wlr_box sub{
            static_cast<int>(std::lround((entry->sx - geometry.x) * fx)),
            static_cast<int>(std::lround((entry->sy - geometry.y) * fy)),
            std::max(1, static_cast<int>(std::lround(width * fx))),
            std::max(1, static_cast<int>(std::lround(height * fy))),
        };
        wlr_scene_node_set_enabled(&entry->buffer->node, true);
        wlr_scene_node_set_position(&entry->buffer->node, sub.x, sub.y);
        wlr_scene_buffer_set_dest_size(entry->buffer, sub.width, sub.height);
        applySurfaceShape(entry->buffer, surface, shape);
        roundToBox(entry->buffer);
        continue;
      }
      // Root surface: crop to the committed content box so CSD shadow padding never leaks into the thumbnail, then
      // scale the visible part of that region onto the card.
      wlr_fbox base{};
      wlr_surface_get_buffer_source_box(surface, &base);
      const double bx = base.width / width;
      const double by = base.height / height;
      wlr_fbox src{base.x + geometry.x * bx, base.y + geometry.y * by, geometry.width * bx, geometry.height * by};
      if (src.x < base.x) {
        src.width -= base.x - src.x;
        src.x = base.x;
      }
      if (src.y < base.y) {
        src.height -= base.y - src.y;
        src.y = base.y;
      }
      src.width = std::min(src.width, base.x + base.width - src.x);
      src.height = std::min(src.height, base.y + base.height - src.y);
      if (src.width <= 0 || src.height <= 0) {
        wlr_scene_node_set_enabled(&entry->buffer->node, false);
        continue;
      }
      wlr_scene_node_set_enabled(&entry->buffer->node, true);
      wlr_scene_node_set_position(&entry->buffer->node, 0, 0);
      wlr_scene_buffer_set_source_box(entry->buffer, &src);
      wlr_scene_buffer_set_dest_size(entry->buffer, layout.width, layout.height);
      applySurfaceShape(entry->buffer, surface, shape);
      roundToBox(entry->buffer);
      root = entry.get();
    }
    return root;
  }

} // namespace umbriel
