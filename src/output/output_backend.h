#pragma once

struct wlr_gamma_control_manager_v1;
struct wlr_session;
struct wlr_tearing_control_manager_v1;

namespace umbriel {

  class ColorManager;
  class ConnectorHdrState;
  class RenderDevice;
  class SessionHandoff;
  class SurfaceColors;

  // What every output is driven with: the device that draws it, the session that lets it show frames, and what clients
  // ask of its color and page flips.
  struct OutputBackend {
    RenderDevice& device;
    wlr_session* session; // null in nested and headless sessions
    SessionHandoff& handoff;
    ConnectorHdrState& connectorHdr;
    ColorManager& colorManager;
    const SurfaceColors& surfaceColors;
    wlr_gamma_control_manager_v1* gamma;
    wlr_tearing_control_manager_v1* tearing;
  };

} // namespace umbriel
