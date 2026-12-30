#include "config/config.h"
#include "layer/layer_surface.h"
#include "overview/overview.h"
#include "overview/window_mirror.h"
#include "scene/desktop_output.h"
#include "scene/surface_colors.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/workspace.h"
// clang-format off
#include <memory>
#include <vector>
#include "wlr.h"
// clang-format on

namespace umbriel {

  // -: background mirrors

  void Overview::collectDesktopSurfaces(const DesktopOutput& output, std::vector<DesktopEntry>& out) const {
    out.clear();
    if (!config().overview.workspaceWallpaper) {
      return;
    }
    // Scene child order is bottom to top, so walking the two layer trees in place reproduces what renders below the
    // windows. Children that are not a mapped layer surface (an unmap snapshot, for instance) have no surface to
    // mirror and drop out here.
    for (const uint32_t layer : {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM}) {
      wlr_scene_tree* layerTree = output.layerTree(layer);
      if (layerTree == nullptr) {
        continue;
      }
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &layerTree->children, link) {
        if (child->type != WLR_SCENE_NODE_TREE || !child->enabled) {
          continue;
        }
        wlr_scene_tree* tree = wlr_scene_tree_from_node(child);
        for (const auto& candidate : m_server->layers().all()) {
          if (!candidate->mapped() || candidate->scene() == nullptr || candidate->scene()->tree != tree) {
            continue;
          }
          wlr_surface* surface = candidate->layerSurface()->surface;
          if (surface->buffer == nullptr || surface->current.width <= 0 || surface->current.height <= 0) {
            break;
          }
          out.push_back({.surface = surface, .tree = tree});
          break;
        }
      }
    }
  }

  void Overview::clearDesktop(OutputState& state) const {
    // Rows hold plain pointers to the copies; destroying each source's mirror destroys its copies.
    forEachBackground(state, [](WorkspaceBackground& background) { background.mirrors.clear(); });
    state.desktop.clear();
  }

  void Overview::refreshDesktop(OutputState& state) {
    std::vector<DesktopEntry> resolved;
    collectDesktopSurfaces(*state.output, resolved);
    bool same = resolved.size() == state.desktop.size();
    for (size_t index = 0; same && index < resolved.size(); ++index) {
      same = state.desktop[index]->surface == resolved[index].surface;
    }
    if (same) {
      // A surface keeps its scene tree, but the tree can be reparented between layers, so refresh the pointer the
      // mirror geometry reads.
      for (size_t index = 0; index < resolved.size(); ++index) {
        state.desktop[index]->tree = resolved[index].tree;
      }
      return;
    }

    clearDesktop(state);
    state.desktop.reserve(resolved.size());
    for (const DesktopEntry& entry : resolved) {
      auto source = std::make_unique<DesktopSurface>();
      source->overview = this;
      source->state = &state;
      source->surface = entry.surface;
      source->tree = entry.tree;
      source->mirror = std::make_unique<SurfaceMirror>(
          entry.surface, SurfaceMirrorOwner{onDesktopSurfaceCommit, onDesktopSurfaceDestroy, source.get()}
      );
      state.desktop.push_back(std::move(source));
    }
    forEachBackground(state, [this, &state](WorkspaceBackground& background) { createRowMirrors(state, background); });
    syncDesktopMirrors(state);
  }

  void Overview::createRowMirrors(OutputState& state, WorkspaceBackground& background) const {
    if (background.content == nullptr) {
      return;
    }
    background.mirrors.reserve(state.desktop.size());
    // Created in stack order, above the fill: scene child order is what keeps a bottom-layer copy over the wallpaper.
    for (const auto& source : state.desktop) {
      wlr_scene_buffer* buffer = source->mirror->addCopy(background.content);
      if (buffer == nullptr) {
        continue;
      }
      (void)umbrielfx_scene_node_share_capture_policy(&buffer->node, &source->tree->node);
      background.mirrors.push_back(std::make_unique<DesktopMirror>(DesktopMirror{source.get(), buffer}));
    }
  }

  void Overview::syncDesktopMirrors(const OutputState& state) const {
    // layoutOutput owns the destination geometry; only the color description follows the live node.
    for (const auto& source : state.desktop) {
      source->mirror->sync(desktopSourceBuffer(*source), m_server->surfaceColors());
    }
  }

  bool Overview::desktopSourceBox(const DesktopSurface& source, wlr_box& out) {
    // The output's layer trees sit at its origin and hold every layer surface as a direct child, so the child's own
    // offset is already output-local. Layout coordinates are unavailable here: the bottom layer is disabled while its
    // copies stand in, and wlr_scene_node_coords reports nothing through a disabled ancestor.
    if (!source.tree->node.enabled) {
      return false;
    }
    out = {source.tree->node.x, source.tree->node.y, source.surface->current.width, source.surface->current.height};
    return out.width > 0 && out.height > 0;
  }

  wlr_scene_buffer* Overview::desktopSourceBuffer(const DesktopSurface& source) {
    return sceneBufferFor(&source.tree->node, source.surface);
  }

  void Overview::onDesktopSurfaceCommit(void* data) {
    auto* source = static_cast<DesktopSurface*>(data);
    source->mirror->sync(desktopSourceBuffer(*source), source->overview->m_server->surfaceColors());
    source->overview->layoutOutput(*source->state);
    wlr_output_schedule_frame(source->state->output->wlr());
  }

  void Overview::onDesktopSurfaceDestroy(void* data) {
    auto* source = static_cast<DesktopSurface*>(data);
    OutputState* state = source->state;
    // Drop this surface's copies only. Re-resolving here would re-bind a surface that is already being destroyed;
    // the next layout notices the shorter stack and rebuilds from what is left.
    forEachBackground(*state, [source](WorkspaceBackground& background) {
      std::erase_if(background.mirrors, [source](const std::unique_ptr<DesktopMirror>& mirror) {
        return mirror->source == source;
      });
    });
    // Deletes the source's mirror, and with it every copy.
    std::erase_if(state->desktop, [source](const std::unique_ptr<DesktopSurface>& candidate) {
      return candidate.get() == source;
    });
    wlr_output_schedule_frame(state->output->wlr());
  }

} // namespace umbriel
