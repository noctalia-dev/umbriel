#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_allocator;
struct wlr_box;
struct wlr_ext_image_capture_source_v1;
struct wlr_renderer;
struct wlr_scene;
struct wlr_scene_tree;

namespace umbriel {

  class SurfaceColors;
  class View;

  // What window capture reads: a scene holding only the client's surfaces, so transparency never reveals the wallpaper,
  // another window, or compositor effects, and the sources clients capture it through.
  class ViewCapture {
  public:
    ViewCapture(View& view, SurfaceColors& colors);
    ~ViewCapture();

    ViewCapture(const ViewCapture&) = delete;
    ViewCapture& operator=(const ViewCapture&) = delete;

    // Null when the scene could not be created, or after close().
    wlr_scene_tree* tree() const;
    // Clips the scene to the window's content box and refreshes the sources.
    void setClip(const wlr_box& clip);

    // The source `client` captures through: its own when it controls the capture scale, the shared one otherwise. Null
    // when none can be made.
    wlr_ext_image_capture_source_v1*
    requestSource(wl_client* client, wl_event_loop* loop, wlr_allocator* allocator, wlr_renderer* renderer);
    bool has(const wlr_ext_image_capture_source_v1* source) const;
    void initRender(wlr_allocator* allocator, wlr_renderer* renderer) const;
    // Stops and forgets every source and destroys the scene. Ends the sessions still reading it, which look the
    // window up again, so the owner calls this while its capture is still reachable.
    void close();

    // Whether captures leave the window out. Blocking stops running copies at once; the sources are destroyed later,
    // since a new session's rule evaluation can be what enabled it.
    bool blocked() const { return m_blocked; }
    void setBlocked(bool blocked);
    // The window's own rule asks for it.
    bool ruleBlocked() const { return m_ruleBlocked; }
    void setRuleBlocked(bool blocked) { m_ruleBlocked = blocked; }

    // Follows the scale of the window's output.
    void syncScale() const;
    // Lets `client` scale its own capture, before it asks for a source. False when it already asked or controls one.
    bool addScaleController(wl_client* client, float factor);
    void setScaleFactor(wl_client* client, float factor);
    void removeScaleController(wl_client* client);

  private:
    struct ScaleClient {
      ViewCapture* owner = nullptr;
      wl_client* client = nullptr;
      float factor = 1.0F;
      bool controller = false;
      bool sourceRequested = false;
      wl_listener destroy{};
    };
    struct Source {
      ViewCapture* owner = nullptr;
      wl_client* client = nullptr; // null for the shared source
      wlr_ext_image_capture_source_v1* source = nullptr;
      float factor = 1.0F;
      bool revoked = false;
      wl_listener sourceDestroy{};
      wl_listener clientDestroy{};
    };
    static void onSourceDestroy(wl_listener* listener, void* data);
    static void onClientDestroy(wl_listener* listener, void* data);
    static void onScaleClientDestroy(wl_listener* listener, void* data);
    ScaleClient& scaleClient(wl_client* client);
    Source* liveSource(const wl_client* client) const;
    void syncScale(const Source& source) const;

    View& m_view;
    wlr_scene* m_scene = nullptr;
    bool m_blocked = false;
    bool m_ruleBlocked = false;
    std::vector<std::unique_ptr<ScaleClient>> m_scaleClients;
    std::vector<std::unique_ptr<Source>> m_sources;
  };

} // namespace umbriel
