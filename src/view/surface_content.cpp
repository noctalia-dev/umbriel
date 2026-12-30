#include "view/surface_content.h"

#include "core/state_events.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace umbriel {

  namespace {
    ContentType surfaceContentType(wlr_content_type_manager_v1* manager, wlr_surface* surface) {
      switch (wlr_surface_get_content_type_v1(manager, surface)) {
      case WP_CONTENT_TYPE_V1_TYPE_PHOTO:
        return ContentType::Photo;
      case WP_CONTENT_TYPE_V1_TYPE_VIDEO:
        return ContentType::Video;
      case WP_CONTENT_TYPE_V1_TYPE_GAME:
        return ContentType::Game;
      case WP_CONTENT_TYPE_V1_TYPE_NONE:
      default:
        return ContentType::None;
      }
    }

    constexpr int contentTypePriority(ContentType type) {
      switch (type) {
      case ContentType::Game:
        return 3;
      case ContentType::Video:
        return 2;
      case ContentType::Photo:
        return 1;
      case ContentType::None:
        return 0;
      }
      return 0;
    }

    bool sceneNodeShowsSurface(wlr_scene_node* node, wlr_surface* surface) {
      switch (node->type) {
      case WLR_SCENE_NODE_BUFFER: {
        wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
        wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
        return sceneSurface != nullptr && sceneSurface->surface == surface;
      }
      case WLR_SCENE_NODE_TREE: {
        wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
        wlr_scene_node* child = nullptr;
        wl_list_for_each(child, &tree->children, link) {
          if (sceneNodeShowsSurface(child, surface)) {
            return true;
          }
        }
        return false;
      }
      default:
        return false;
      }
    }
  } // namespace

  wlr_scene_node* surfaceTreeNode(wlr_scene_tree* contentTree, wlr_surface* rootSurface) {
    wlr_scene_node* child = nullptr;
    wl_list_for_each(child, &contentTree->children, link) {
      if (child->type == WLR_SCENE_NODE_TREE && sceneNodeShowsSurface(child, rootSurface)) {
        return child;
      }
    }
    return nullptr;
  }

  SurfaceContent::SurfaceContent(View& view, const ViewServices& services)
      : m_view(view), m_events(services.session.events), m_contentTypes(services.protocols.contentTypes) {}

  SurfaceContent::~SurfaceContent() { clear(); }

  void SurfaceContent::onCommit(wl_listener* listener, void* /*data*/) {
    Watch* watch;
    watch = wl_container_of(listener, watch, commit);
    watch->owner->sync(watch->surface);
    watch->owner->m_view.blur().syncClient(watch->surface);
  }

  void SurfaceContent::onNewSubsurface(wl_listener* listener, void* data) {
    Watch* watch;
    watch = wl_container_of(listener, watch, newSubsurface);
    auto* subsurface = static_cast<wlr_subsurface*>(data);
    watch->owner->watchTree(subsurface->surface, subsurface);
    watch->owner->sync();
  }

  void SurfaceContent::onSubsurfaceDestroy(wl_listener* listener, void* /*data*/) {
    Watch* watch;
    watch = wl_container_of(listener, watch, subsurfaceDestroy);
    watch->subsurface = nullptr;
    wl_list_remove(&watch->subsurfaceDestroy.link);
    watch->owner->sync();
  }

  void SurfaceContent::onDestroy(wl_listener* listener, void* /*data*/) {
    Watch* watch;
    watch = wl_container_of(listener, watch, destroy);
    SurfaceContent* self = watch->owner;
    wl_list_remove(&watch->commit.link);
    wl_list_remove(&watch->newSubsurface.link);
    if (watch->subsurface != nullptr) {
      wl_list_remove(&watch->subsurfaceDestroy.link);
    }
    wl_list_remove(&watch->destroy.link);
    std::erase_if(self->m_watches, [watch](const auto& candidate) { return candidate.get() == watch; });
  }

  void SurfaceContent::watchTree(wlr_surface* root, wlr_subsurface* attachment) {
    if (root == nullptr) {
      return;
    }
    watch(root, attachment);

    wlr_subsurface* child;
    wl_list_for_each(child, &root->current.subsurfaces_below, current.link) { watchTree(child->surface, child); }
    wl_list_for_each(child, &root->current.subsurfaces_above, current.link) { watchTree(child->surface, child); }
  }

  void SurfaceContent::watch(wlr_surface* surface, wlr_subsurface* attachment) {
    if (surface == nullptr) {
      return;
    }

    const auto existing =
        std::ranges::find_if(m_watches, [surface](const auto& watch) { return watch->surface == surface; });
    if (existing != m_watches.end()) {
      Watch& watch = **existing;
      if (watch.subsurface == nullptr && attachment != nullptr) {
        watch.subsurface = attachment;
        watch.subsurfaceDestroy.notify = onSubsurfaceDestroy;
        wl_signal_add(&attachment->events.destroy, &watch.subsurfaceDestroy);
      }
      return;
    }

    auto watch = std::make_unique<Watch>();
    watch->owner = this;
    watch->surface = surface;
    watch->subsurface = attachment;
    watch->contentType = surfaceContentType(m_contentTypes, surface);
    watch->commit.notify = onCommit;
    wl_signal_add(&surface->events.commit, &watch->commit);
    watch->newSubsurface.notify = onNewSubsurface;
    wl_signal_add(&surface->events.new_subsurface, &watch->newSubsurface);
    if (watch->subsurface != nullptr) {
      watch->subsurfaceDestroy.notify = onSubsurfaceDestroy;
      wl_signal_add(&watch->subsurface->events.destroy, &watch->subsurfaceDestroy);
    }
    watch->destroy.notify = onDestroy;
    wl_signal_add(&surface->events.destroy, &watch->destroy);
    m_watches.push_back(std::move(watch));
  }

  void SurfaceContent::clear() {
    for (const auto& watch : m_watches) {
      wl_list_remove(&watch->commit.link);
      wl_list_remove(&watch->newSubsurface.link);
      if (watch->subsurface != nullptr) {
        wl_list_remove(&watch->subsurfaceDestroy.link);
      }
      wl_list_remove(&watch->destroy.link);
    }
    m_watches.clear();
  }

  void SurfaceContent::sync(wlr_surface* committedSurface) {
    if (committedSurface != nullptr) {
      const auto committed = std::ranges::find_if(m_watches, [committedSurface](const auto& watch) {
        return watch->surface == committedSurface;
      });
      if (committed != m_watches.end()) {
        (*committed)->contentType = surfaceContentType(m_contentTypes, committedSurface);
      }
    }

    struct Context {
      const SurfaceContent* self;
      ContentType effective = ContentType::None;
    } context{this};
    wlr_surface_for_each_surface(
        m_view.role().surface(),
        [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
          auto& context = *static_cast<Context*>(data);
          const auto watch = std::ranges::find_if(context.self->m_watches, [surface](const auto& candidate) {
            return candidate->surface == surface;
          });
          if (watch == context.self->m_watches.end()) {
            return;
          }

          if (contentTypePriority((*watch)->contentType) > contentTypePriority(context.effective)) {
            context.effective = (*watch)->contentType;
          }
        },
        &context
    );
    const ContentType next = context.effective;
    if (next == m_type) {
      return;
    }
    m_type = next;
    m_events.changed(StateEvent::Windows);
    if (m_view.mapped()) {
      if (!m_view.rules().opening().contentTypeSettled && next != ContentType::None) {
        m_view.rules().settleContentType();
        m_view.openingRules().applySettled();
        return;
      }
      m_view.ruleEffects().apply();
    }
  }

} // namespace umbriel
