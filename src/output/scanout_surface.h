#pragma once

#include <wayland-server-core.h>

struct wlr_output;
struct wlr_surface;

namespace umbriel {

  // Keep the exact surface, not the scene node (invalidated by scene changes) or its root toplevel.
  // A remap of the same wl_surface must earn direct scanout again.
  class ScanoutSurface {
  public:
    ScanoutSurface() = default;
    explicit ScanoutSurface(wlr_output* output);
    ~ScanoutSurface();
    ScanoutSurface(const ScanoutSurface&) = delete;
    ScanoutSurface& operator=(const ScanoutSurface&) = delete;

    void set(wlr_surface* surface);
    wlr_surface* surface() const { return m_surface; }

    static bool active(wlr_surface* surface);

  private:
    static void onOutputCommit(wl_listener* listener, void* data);
    static void onOutputDestroy(wl_listener* listener, void* data);
    void detach();
    static void onUnmap(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);

    wlr_surface* m_surface = nullptr;
    wl_listener m_unmap{};
    wl_listener m_destroy{};
    wl_listener m_outputCommit{};
    wl_listener m_outputDestroy{};
  };

} // namespace umbriel
