#include "overview/desktop_mirrors.h"

#include "config/config.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "overview/preview_nodes.h"
#include "overview/surface_mirror.h"
#include "scene/desktop_output.h"
#include "wlr.h"

#include <algorithm>
#include <utility>

extern "C" {
#include <umbrielfx/render/effect.h>
}

namespace umbriel {

  DesktopMirrors::DesktopMirrors(
      const DesktopOutput& output, const LayerSurfaces& layers, const SurfaceColors& colors, bool mirrorBottomLayer,
      std::function<void()> committed
  )
      : m_output(output), m_layers(layers), m_colors(colors), m_mirrorBottomLayer(mirrorBottomLayer),
        m_committed(std::move(committed)) {}

  // Viewports hold plain pointers to the copies; destroying each source's mirror destroys its copies.
  DesktopMirrors::~DesktopMirrors() = default;

  wlr_box DesktopMirrors::Source::box() const {
    // The output's layer trees sit at its origin and hold every layer surface as a direct child, so the child's own
    // offset is already output-local. Layout coordinates are unavailable here: the bottom layer is disabled while its
    // copies stand in, and wlr_scene_node_coords reports nothing through a disabled ancestor.
    if (!tree->node.enabled) {
      return {};
    }
    return {tree->node.x, tree->node.y, surface->current.width, surface->current.height};
  }

  wlr_scene_buffer* DesktopMirrors::Source::buffer() const { return sceneBufferFor(&tree->node, surface); }

  DesktopMirrors::Viewport& DesktopMirrors::open(wlr_scene_tree* parent) {
    Viewport& viewport = m_viewports.emplace_back(Viewport{.parent = parent, .copies = {}});
    fill(viewport);
    for (const auto& source : m_sources) {
      sync(*source);
    }
    return viewport;
  }

  void DesktopMirrors::close(const Viewport& viewport) {
    m_viewports.remove_if([&viewport](const Viewport& candidate) { return &candidate == &viewport; });
  }

  std::vector<DesktopMirrors::Entry> DesktopMirrors::resolve() const {
    std::vector<Entry> stack;
    // Scene child order is bottom to top, so walking the two layer trees in place reproduces what renders below the
    // windows. Children that are not a mapped layer surface (an unmap snapshot, for instance) have no surface to
    // mirror and drop out here.
    for (const uint32_t layer : {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM}) {
      const bool bottomLayer = layer == ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
      if (bottomLayer ? !m_mirrorBottomLayer : !config().overview.workspaceWallpaper) {
        continue;
      }
      wlr_scene_tree* layerTree = m_output.layerTree(layer);
      if (layerTree == nullptr) {
        continue;
      }
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &layerTree->children, link) {
        if (child->type != WLR_SCENE_NODE_TREE || !child->enabled) {
          continue;
        }
        wlr_scene_tree* tree = wlr_scene_tree_from_node(child);
        const auto shown = std::ranges::find_if(m_layers.all(), [tree](const auto& candidate) {
          return candidate->mapped() && candidate->scene() != nullptr && candidate->scene()->tree == tree;
        });
        if (shown == m_layers.all().end()) {
          continue;
        }
        wlr_surface* surface = (*shown)->layerSurface()->surface;
        if (surface->buffer != nullptr && surface->current.width > 0 && surface->current.height > 0) {
          stack.push_back({.surface = surface, .tree = tree, .bottomLayer = bottomLayer});
        }
      }
    }
    return stack;
  }

  void DesktopMirrors::refresh() {
    const std::vector<Entry> stack = resolve();
    if (std::ranges::equal(stack, m_sources, {}, &Entry::surface, [](const auto& source) { return source->surface; })) {
      // A surface keeps its scene tree, but the tree can be reparented between layers, so refresh what the copies are
      // placed from.
      for (size_t index = 0; index < stack.size(); ++index) {
        m_sources[index]->tree = stack[index].tree;
        m_sources[index]->bottomLayer = stack[index].bottomLayer;
      }
      return;
    }

    for (Viewport& viewport : m_viewports) {
      viewport.copies.clear();
    }
    m_sources.clear();
    m_sources.reserve(stack.size());
    for (const Entry& entry : stack) {
      auto source = std::make_unique<Source>(Source{
          .owner = this,
          .surface = entry.surface,
          .tree = entry.tree,
          .bottomLayer = entry.bottomLayer,
          .mirror = nullptr,
      });
      source->mirror =
          std::make_unique<SurfaceMirror>(entry.surface, SurfaceMirrorOwner{onCommit, onDestroy, source.get()});
      m_sources.push_back(std::move(source));
    }
    for (Viewport& viewport : m_viewports) {
      fill(viewport);
    }
    for (const auto& source : m_sources) {
      sync(*source);
    }
  }

  void DesktopMirrors::fill(Viewport& viewport) const {
    if (viewport.parent == nullptr) {
      return;
    }
    viewport.copies.reserve(m_sources.size());
    // Created in stack order, above the fill: scene child order is what keeps a bottom-layer copy over the wallpaper.
    for (const auto& source : m_sources) {
      if (wlr_scene_buffer* buffer = source->mirror->addCopy(viewport.parent)) {
        (void)umbrielfx_scene_node_share_capture_policy(&buffer->node, &source->tree->node);
        viewport.copies.push_back({.source = source.get(), .buffer = buffer});
      }
    }
  }

  // Layout owns the copies' geometry; only the content and color description follow the live node.
  void DesktopMirrors::sync(const Source& source) const { source.mirror->sync(source.buffer(), m_colors); }

  void DesktopMirrors::onCommit(void* data) {
    const auto* source = static_cast<Source*>(data);
    source->owner->sync(*source);
    source->owner->m_committed();
  }

  void DesktopMirrors::onDestroy(void* data) {
    const auto* source = static_cast<Source*>(data);
    DesktopMirrors& self = *source->owner;
    // Drop this surface's copies only. Re-resolving here would re-bind a surface that is already being destroyed; the
    // next layout notices the shorter stack and copies what is left.
    for (Viewport& viewport : self.m_viewports) {
      std::erase_if(viewport.copies, [source](const Copy& copy) { return copy.source == source; });
    }
    // Deletes the source's mirror, and with it every copy.
    std::erase_if(self.m_sources, [source](const auto& candidate) { return candidate.get() == source; });
    wlr_output_schedule_frame(self.m_output.wlr());
  }

} // namespace umbriel
