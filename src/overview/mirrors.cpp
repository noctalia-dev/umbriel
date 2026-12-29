#include "config/config.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/color_manager.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/workspace.h"
// clang-format off
#include <memory>
#include <vector>
#include "wlr.h"
// clang-format on

namespace umbriel {

  namespace {
    wlr_scene_buffer* sourceBufferForSurface(wlr_scene_node* node, wlr_surface* surface) {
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
        if (wlr_scene_buffer* buffer = sourceBufferForSurface(child, surface)) {
          return buffer;
        }
      }
      return nullptr;
    }
  } // namespace

  // The size `surface` is shown at in its view, through the view's scene buffer `source`. It differs from the surface
  // size when the view draws the surface scaled.
  void Overview::viewSurfaceSize(wlr_scene_buffer* source, const wlr_surface* surface, int* width, int* height) {
    if (wlr_scene_surface* sceneSurface = source != nullptr ? wlr_scene_surface_try_from_buffer(source) : nullptr) {
      wlr_scene_surface_get_size(sceneSurface, width, height);
      return;
    }
    *width = surface->current.width;
    *height = surface->current.height;
  }

  // -: background mirrors

  void Overview::collectDesktopSurfaces(const Output& output, std::vector<DesktopEntry>& out) const {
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
        for (const auto& candidate : m_server->layerSurfaces()) {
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
      source->mirror->sync(desktopSourceBuffer(*source), m_server->colorManager());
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
    return sourceBufferForSurface(&source.tree->node, source.surface);
  }

  void Overview::onDesktopSurfaceCommit(void* data) {
    auto* source = static_cast<DesktopSurface*>(data);
    source->mirror->sync(desktopSourceBuffer(*source), source->overview->m_server->colorManager());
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

  // -: card surfaces

  void Overview::syncCardBuffer(CardSurface& entry) {
    wlr_surface* surface = entry.surface;
    if (surface == nullptr || entry.mirror == nullptr || entry.buffer == nullptr) {
      return;
    }
    // Protocol-derived display properties (alpha-modifier, color management) are clip-independent, so the view's
    // scene buffer is a safe color source. layoutCard then re-crops the root surface and re-scales every entry for
    // the thumbnail.
    entry.mirror->sync(entry.sourceBuffer, entry.card->overview->m_server->colorManager());
    int width = 0;
    int height = 0;
    viewSurfaceSize(entry.sourceBuffer, surface, &width, &height);
    wlr_scene_buffer_set_dest_size(entry.buffer, width, height);
    wlr_scene_buffer_set_opaque_region(entry.buffer, &surface->opaque_region);
    if (const wlr_scene_buffer* source = entry.sourceBuffer) {
      wlr_scene_buffer_set_opacity(entry.buffer, source->opacity);
    }
  }

  void Overview::forEachCardSurface(Card* card, void (*visit)(wlr_surface*, int, int, void*)) {
    View* view = card->view;
    wlr_surface* root = view->rootSurface();
    if (root == nullptr) {
      return;
    }
    CardWalk own{.card = card, .view = view};
    wlr_surface_for_each_surface(root, visit, &own);
    if (view->attachments().empty()) {
      return;
    }
    // A dialog hangs in the window's frame, so the scene holds both at their real offset.
    wlr_scene_buffer* rootBuffer = sourceBufferForSurface(&view->sceneTree()->node, root);
    if (rootBuffer == nullptr) {
      return;
    }
    int rootX = 0;
    int rootY = 0;
    wlr_scene_node_coords(&rootBuffer->node, &rootX, &rootY);
    const auto walk = [&](const auto& self, const View* parent) -> void {
      for (View* dialog : parent->attachments()) {
        wlr_surface* surface = dialog->rootSurface();
        wlr_scene_buffer* buffer =
            surface != nullptr ? sourceBufferForSurface(&dialog->sceneTree()->node, surface) : nullptr;
        if (buffer != nullptr) {
          int x = 0;
          int y = 0;
          wlr_scene_node_coords(&buffer->node, &x, &y);
          CardWalk offset{.card = card, .view = dialog, .dx = x - rootX, .dy = y - rootY};
          wlr_surface_for_each_surface(surface, visit, &offset);
        }
        self(self, dialog);
      }
    };
    walk(walk, view);
  }

  void Overview::addCardSurface(wlr_surface* surface, int sx, int sy, void* data) {
    const auto* walk = static_cast<const CardWalk*>(data);
    Card* card = walk->card;
    wlr_scene_buffer* source = sourceBufferForSurface(&walk->view->sceneTree()->node, surface);
    if (source == nullptr) {
      return;
    }
    auto entry = std::make_unique<CardSurface>();
    entry->card = card;
    entry->view = walk->view;
    entry->surface = surface;
    entry->sourceBuffer = source;
    entry->sx = sx + walk->dx;
    entry->sy = sy + walk->dy;
    entry->isRoot = surface == card->view->rootSurface();
    entry->mirror = std::make_unique<SurfaceMirror>(
        surface, SurfaceMirrorOwner{onCardSurfaceCommit, onCardSurfaceDestroy, entry.get()}
    );
    entry->buffer = entry->mirror->addCopy(card->surfaceTree);
    if (entry->buffer == nullptr) {
      return;
    }
    if (card->miniContent != nullptr) {
      entry->miniBuffer = entry->mirror->addCopy(card->miniContent);
    }
    syncCardBuffer(*entry);
    card->surfaces.push_back(std::move(entry));
  }

  void Overview::syncCardSurface(wlr_surface* surface, int sx, int sy, void* data) {
    const auto* walk = static_cast<const CardWalk*>(data);
    for (const auto& entry : walk->card->surfaces) {
      if (entry->surface == surface) {
        // A surface given a new subsurface role has a new scene node; the old one went with the old role.
        entry->sourceBuffer = sourceBufferForSurface(&walk->view->sceneTree()->node, surface);
        if (entry->sourceBuffer == nullptr) {
          return;
        }
        entry->inTree = true;
        entry->sx = sx + walk->dx;
        entry->sy = sy + walk->dy;
        syncCardBuffer(*entry);
        return;
      }
    }
    addCardSurface(surface, sx, sy, data);
  }

  void Overview::syncCardSurfaces(Card* card) {
    for (const auto& entry : card->surfaces) {
      entry->inTree = false;
    }
    forEachCardSurface(card, syncCardSurface);
  }

  void Overview::onCardSurfaceDestroy(void* data) {
    auto* entry = static_cast<CardSurface*>(data);
    // Deletes the entry's mirror, and with it the card's copy.
    std::erase_if(entry->card->surfaces, [entry](const std::unique_ptr<CardSurface>& candidate) {
      return candidate.get() == entry;
    });
  }

} // namespace umbriel
