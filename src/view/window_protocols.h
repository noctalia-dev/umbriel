#pragma once

#include "view/popup.h"

#include <functional>
#include <wayland-server-core.h>

struct wlr_seat;
struct wlr_server_decoration_manager;
struct wlr_xdg_shell;
struct wlr_xdg_toplevel;

namespace umbriel {

  class View;
  class ViewRegistry;

  // The globals clients create and describe their windows with: xdg-shell and its foreign, dialog, tag, icon and
  // decoration extensions. Hands every request to the window it is for.
  class WindowProtocols {
  public:
    struct Hooks {
      // Registers a window for the toplevel.
      std::function<View&(wlr_xdg_toplevel* toplevel)> toplevelCreated;
    };

    // Throws std::runtime_error when a global cannot be created.
    WindowProtocols(wl_display* display, ViewRegistry& registry, const PopupServices& popups, Hooks hooks);
    ~WindowProtocols() = default;

    WindowProtocols(const WindowProtocols&) = delete;
    WindowProtocols& operator=(const WindowProtocols&) = delete;

    // Stops handing requests to windows, before they go. Popup grabs are still known until the display goes.
    void disconnect();
    // An xdg popup holds both the pointer and the keyboard of `seat`.
    bool popupGrabs(const wlr_seat* seat) const;

  private:
    static void
    onProtocolMessage(void* data, wl_protocol_logger_type direction, const wl_protocol_logger_message* message);
    static void onNewToplevel(wl_listener* listener, void* data);
    static void onNewPopup(wl_listener* listener, void* data);
    static void onNewDialog(wl_listener* listener, void* data);
    static void onSetTag(wl_listener* listener, void* data);
    static void onSetIcon(wl_listener* listener, void* data);
    static void onNewDecoration(wl_listener* listener, void* data);
    static void onNewLegacyDecoration(wl_listener* listener, void* data);

    ViewRegistry& m_registry;
    PopupServices m_popups;
    Hooks m_hooks;
    wl_protocol_logger* m_logger = nullptr;
    wlr_xdg_shell* m_shell = nullptr;
    wlr_server_decoration_manager* m_legacyDecorations = nullptr;
    wl_listener m_newToplevel{};
    wl_listener m_newPopup{};
    wl_listener m_newDialog{};
    wl_listener m_setTag{};
    wl_listener m_setIcon{};
    wl_listener m_newDecoration{};
    wl_listener m_newLegacyDecoration{};
  };

} // namespace umbriel
