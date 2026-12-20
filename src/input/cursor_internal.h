#pragma once

#include "workspace/tab_presenter.h"

#include <cstdint>
#include <optional>

struct wlr_scene;
struct wlr_surface;

namespace umbriel {

  class LayerSurface;
  class Server;
  class View;

  // Helpers shared by the Cursor implementation files.
  namespace cursor_detail {
    // Mod+right-click pairing and the motion threshold that promotes its deferred resize grab share one boundary:
    // inside it a press may still pair up, so no grab may run and drop the layout's maximize bookkeeping.
    inline constexpr uint32_t kDoubleClickMsec = 300;
    inline constexpr double kDoubleClickSlop = 8.0;

    // Panels (top/overlay) keep working inside the overview; background and bottom layers belong to its backdrop.
    bool overviewPassthroughLayer(const LayerSurface* layer);
    bool isXdgPopupSurface(wlr_surface* surface);
    // The tab bar slot under a layout point on that output's active workspace, unless the hit surface covers it.
    std::optional<TabHit> tabBarHitAt(
        Server& server, double lx, double ly, const wlr_surface* hitSurface, const View* hitView,
        const LayerSurface* hitLayer
    );
    // `scale` is the surface-local units per layout unit in `target`.
    bool surfaceLocalCoordinates(
        wlr_scene* scene, wlr_surface* target, double scale, double lx, double ly, double* sx, double* sy
    );
    // Inverse of surfaceLocalCoordinates. Returns false when `target` is absent from the scene or the point lies
    // outside its clip rectangle.
    bool surfaceLayoutCoordinates(
        wlr_scene* scene, wlr_surface* target, double scale, double sx, double sy, double* lx, double* ly
    );
  } // namespace cursor_detail

} // namespace umbriel
