#pragma once

#include "config/rules.h"

#include <memory>
#include <vector>

extern "C" {
#include <wayland-server-core.h>
}

struct wlr_content_type_manager_v1;
struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_subsurface;
struct wlr_surface;

namespace umbriel {

  // Direct child of a window's content tree that holds the subsurface tree of `rootSurface`, or null.
  wlr_scene_node* surfaceTreeNode(wlr_scene_tree* contentTree, wlr_surface* rootSurface);

  class StateEvents;
  class View;

  // The content type of a window: the most demanding one any of its surfaces declares.
  class SurfaceContent {
  public:
    SurfaceContent(View& view, StateEvents& events, wlr_content_type_manager_v1* contentTypes);
    ~SurfaceContent();

    SurfaceContent(const SurfaceContent&) = delete;
    SurfaceContent& operator=(const SurfaceContent&) = delete;

    ContentType type() const { return m_type; }
    // Re-reads the type of `committedSurface` and picks the window's again.
    void sync(wlr_surface* committedSurface = nullptr);
    // Follows `root` and every subsurface it has or gets.
    void watchTree(wlr_surface* root, wlr_subsurface* attachment = nullptr);
    void clear();

  private:
    struct Watch {
      SurfaceContent* owner = nullptr;
      wlr_surface* surface = nullptr;
      wlr_subsurface* subsurface = nullptr;
      ContentType contentType = ContentType::None;
      wl_listener commit{};
      wl_listener newSubsurface{};
      wl_listener subsurfaceDestroy{};
      wl_listener destroy{};
    };

    static void onCommit(wl_listener* listener, void* data);
    static void onNewSubsurface(wl_listener* listener, void* data);
    static void onSubsurfaceDestroy(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    void watch(wlr_surface* surface, wlr_subsurface* attachment);

    View& m_view;
    StateEvents& m_events;
    wlr_content_type_manager_v1* m_contentTypes;

    ContentType m_type = ContentType::None;
    std::vector<std::unique_ptr<Watch>> m_watches;
  };

} // namespace umbriel
