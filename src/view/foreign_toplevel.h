#pragma once

#include <functional>
#include <optional>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_ext_foreign_toplevel_handle_v1;
struct wlr_foreign_toplevel_handle_v1;
struct wlr_ext_foreign_toplevel_list_v1;
struct wlr_foreign_toplevel_manager_v1;
struct wlr_output;
struct wlr_surface;

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class FocusManager;
  class Overview;
  class View;
  struct ViewServices;

  // How taskbars and window lists see one window, and what they ask of it: its wlr and ext foreign-toplevel handles.
  class ForeignToplevel {
  public:
    ForeignToplevel(View& view, const ViewServices& services);
    ~ForeignToplevel() { withdraw(); }

    ForeignToplevel(const ForeignToplevel&) = delete;
    ForeignToplevel& operator=(const ForeignToplevel&) = delete;

    // Lists the window. Until then, and after withdraw(), the calls below do nothing.
    void announce();
    void withdraw();

    wlr_ext_foreign_toplevel_handle_v1* extHandle() const { return m_ext; }
    // The window id the ext-foreign-toplevel protocol hands to clients, which the IPC surface reuses verbatim for its
    // own window identity. Null only while no ext handle exists.
    const char* identifier() const;

    void syncIdentity();
    void syncState();
    void setActivated(bool activated);
    void setMinimized(bool minimized);
    // Advertises membership of `output` alone; null leaves the current one.
    void setOutput(DesktopOutput* output);
    // The same for the output the window's workspace is on.
    void enterOutput();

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

    View& m_view;
    const DesktopOutputs& m_outputs;
    FocusManager& m_focus;
    const Overview& m_overview;
    const std::function<void(View&)>& m_warpPointer;
    wlr_foreign_toplevel_manager_v1* m_manager;
    wlr_ext_foreign_toplevel_list_v1* m_extList;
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
