#pragma once

#include "focus/desktop.h"
#include "scene/scene_context.h"

#include <functional>
#include <wayland-server-core.h>

struct wlr_renderer;

namespace umbriel {

  class BackendManager;
  class RenderDevice;
  class SessionState;

  // Rebuilds the renderer after its GPU context was invalidated (GPU reset, VRAM lost after suspend, driver-detected
  // hang), which GL calls into a dead context cannot recover from, or when an output refuses every frame it draws.
  class RendererRecovery {
  public:
    struct Hooks {
      // Screenshots being taken hold resources of the old renderer.
      std::function<void()> cancelScreenshots;
      // No usable renderer could replace the lost one.
      std::function<void()> failed;
    };

    RendererRecovery(
        BackendManager& backend, RenderDevice& device, const SessionState& session, const SceneContext& scene,
        const Desktop& desktop, Hooks hooks
    );
    ~RendererRecovery();

    RendererRecovery(const RendererRecovery&) = delete;
    RendererRecovery& operator=(const RendererRecovery&) = delete;

    // Watches the device's renderer, and recovers from idles of `loop`.
    void watch(wl_event_loop* loop);
    // Replaces a renderer that still works, with every display off meanwhile. If that fails the old one stays in use.
    void rebuild();

  private:
    static void onLost(wl_listener* listener, void* data);
    static void onIdle(void* data);
    void schedule();
    void recover();
    void recoverOutputs();
    bool replaceRenderer();
    void rebindEffects();

    BackendManager& m_backend;
    RenderDevice& m_device;
    const SessionState& m_session;
    SceneContext m_scene;
    Desktop m_desktop;
    Hooks m_hooks;
    wl_event_loop* m_loop = nullptr;
    // Coalesces losses until their signal dispatch and the active render calls have unwound.
    wl_event_source* m_idle = nullptr;
    bool m_contextLost = false;
    bool m_cycleOutputs = false;
    wl_listener m_lost{};
  };

} // namespace umbriel
