#pragma once

#include "workspace/tab_presenter.h"

#include <optional>

struct wlr_scene;
struct wlr_surface;

namespace umbriel {

  class LayerSurface;
  struct InputTargets;
  struct SurfaceHit;

  // How input reads what a hit test found.

  // A position on a client surface, in its own units.
  struct SurfacePoint {
    double sx = 0;
    double sy = 0;
  };

  // Panels (top and overlay layers) keep working inside the overview. Background- and bottom-layer surfaces are part of
  // the inert backdrop behind the filmstrip, so their clicks belong to the overview instead.
  bool overviewPassthroughLayer(const LayerSurface* layer);
  bool isXdgPopupSurface(wlr_surface* surface);
  // The tab bar slot under a layout point on that output's active workspace, unless `hit` found something above the
  // bar.
  std::optional<TabHit> tabBarHitAt(const InputTargets& targets, double lx, double ly, const SurfaceHit& hit);
  // Where a layout point lies on `surface`, whether or not it is on top there. `scale` is the surface's units per
  // layout unit.
  std::optional<SurfacePoint>
  surfacePointAt(wlr_scene* scene, wlr_surface* surface, double scale, double lx, double ly);

} // namespace umbriel
