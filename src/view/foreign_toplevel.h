#pragma once

#include <optional>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_ext_foreign_toplevel_handle_v1;
struct wlr_foreign_toplevel_handle_v1;
struct wlr_output;
struct wlr_surface;

namespace umbriel {

  class Server;
  class View;

  // How taskbars and window lists see one window, and what they ask of it: its wlr and ext foreign-toplevel handles.
  class ForeignToplevel {
  public:
    ForeignToplevel(Server& server, View& view);
    ~ForeignToplevel();

    ForeignToplevel(const ForeignToplevel&) = delete;
    ForeignToplevel& operator=(const ForeignToplevel&) = delete;

    wlr_ext_foreign_toplevel_handle_v1* extHandle() const { return m_ext; }

    void syncIdentity();
    void syncState();
    void setActivated(bool activated);
    void setMinimized(bool minimized);
    // Advertises membership of `output` alone; null leaves the current one.
    void setOutput(wlr_output* output);

    // Where a panel wants the window to minimize to, in layout coordinates. Null unless the panel is mapped on the
    // window's own output.
    std::optional<wlr_box> minimizeRectangle() const;

  private:
    static void onActivate(wl_listener* listener, void* data);
    static void onClose(wl_listener* listener, void* data);
    static void onMinimize(wl_listener* listener, void* data);
    static void onSetRectangle(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onExtDestroy(wl_listener* listener, void* data);
    static void onRectangleSurfaceDestroy(wl_listener* listener, void* data);
    void handleActivate();
    void clearRectangle();
    void removeListeners();

    Server& m_server;
    View& m_view;
    wlr_foreign_toplevel_handle_v1* m_handle = nullptr;
    wlr_ext_foreign_toplevel_handle_v1* m_ext = nullptr;
    wlr_output* m_output = nullptr;
    wlr_surface* m_rectangleSurface = nullptr;
    wlr_box m_rectangle{};
    wl_listener m_activate{};
    wl_listener m_close{};
    wl_listener m_minimize{};
    wl_listener m_setRectangle{};
    wl_listener m_destroy{};
    wl_listener m_extDestroy{};
    wl_listener m_rectangleSurfaceDestroy{};
  };

} // namespace umbriel
