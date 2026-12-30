#pragma once

#include <cstdint>
#include <vector>
#include <wayland-server-core.h>

struct wlr_data_source;
struct wlr_drag;
struct wlr_seat;
struct wlr_xdg_toplevel;

namespace umbriel {
  class Cursor;
  class SessionState;
  class View;

  // xdg-toplevel-drag-v1 augments wlroots' data drag with an attached window.
  class ToplevelDragManager {
  public:
    ToplevelDragManager(wlr_seat* seat, const SessionState& session, Cursor& cursor);
    ~ToplevelDragManager();
    ToplevelDragManager(const ToplevelDragManager&) = delete;
    ToplevelDragManager& operator=(const ToplevelDragManager&) = delete;

    void start(wlr_drag* drag);
    void finish();
    void dropWithoutTarget(uint32_t button);
    bool active() const { return m_active != nullptr; }
    bool rejectSelection(wlr_data_source* source);
    bool attached(const wlr_xdg_toplevel* toplevel) const;
    void mapped(View* view, bool tileOnDrop);
    void unmapped(View* view);

  private:
    struct Drag;
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void destroyManager(wl_resource* resource);
    static void getDrag(wl_client* client, wl_resource* resource, uint32_t id, wl_resource* source);
    static void destroyDrag(wl_resource* resource);
    static void requestDestroy(wl_client* client, wl_resource* resource);
    static void attach(wl_client* client, wl_resource* resource, wl_resource* toplevel, int32_t x, int32_t y);
    static void sourceDestroyed(wl_listener* listener, void* data);
    static void toplevelDestroyed(wl_listener* listener, void* data);
    static void dropped(wl_listener* listener, void* data);
    void detach(Drag& drag);
    void move(Drag& drag, bool tileOnDrop);

    wlr_seat* m_seat;
    const SessionState& m_session;
    Cursor& m_cursor;
    wl_global* m_global = nullptr;
    std::vector<wl_resource*> m_bindings;
    std::vector<Drag*> m_drags;
    Drag* m_active = nullptr;
  };
} // namespace umbriel
