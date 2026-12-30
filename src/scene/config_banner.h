#pragma once

#include "scene/surface_shadow.h"

#include <vector>

struct wl_event_loop;
struct wl_event_source;
struct wlr_scene_tree;

namespace umbriel {
  struct ConfigDiagnostic;
  class DesktopOutputs;

  // Configuration diagnostics panel, drawn with the same chrome as the
  // cheatsheet and the session-quit confirmation: shadow, severity-colored
  // border, rounded background. Errors stay up, warnings auto-hide; a click on
  // the panel dismisses either.
  class ConfigBanner {
  public:
    ConfigBanner(const DesktopOutputs& outputs, wl_event_loop* loop, wlr_scene_tree* parent);
    ~ConfigBanner();

    ConfigBanner(const ConfigBanner&) = delete;
    ConfigBanner& operator=(const ConfigBanner&) = delete;

    void show(const std::vector<ConfigDiagnostic>& diagnostics);
    void hide();
    bool visible() const { return m_tree != nullptr; }
    // Layout-coordinate hit test; a click anywhere on the panel dismisses it.
    bool contains(double lx, double ly) const;
    void relayout();

  private:
    void render(const std::vector<ConfigDiagnostic>& diagnostics);

    const DesktopOutputs& m_outputs;
    wl_event_loop* m_loop;
    wlr_scene_tree* m_parent;
    wlr_scene_tree* m_tree = nullptr;
    SurfaceShadow m_shadow;
    wl_event_source* m_hideTimer = nullptr;
    std::vector<ConfigDiagnostic> m_lastDiagnostics;
    int m_x = 0, m_y = 0, m_width = 0, m_height = 0;
    bool m_persistent = false; // true when errors present
  };

} // namespace umbriel
