#pragma once

#include "scene/surface_hit.h"

#include <cstdint>
#include <wayland-server-core.h>

struct wlr_scene;

namespace umbriel {

  class SessionState;

  // The last pointer hit test, reused for the next motion's old position and for frames where only the cursor moved.
  // It stays current while no scene update or input change arrives, so anything that changes what a hit test finds must
  // report one of them. A session lock, which hides every window before it touches the scene, is checked on its own.
  // Pinned by the harness checks focus/hover_motion_burst and focus/column_move_hover.
  class PointerHit {
  public:
    struct Found {
      double x = 0;
      double y = 0;
      uint64_t sceneUpdates = 0;
      SurfaceHit surface;
      bool valid = false;
    };

    PointerHit(wlr_scene* scene, const SessionState& session);
    ~PointerHit();

    PointerHit(const PointerHit&) = delete;
    PointerHit& operator=(const PointerHit&) = delete;

    void remember(double lx, double ly, const SurfaceHit& surface);
    void forget() { m_last.valid = false; }
    const Found& last() const { return m_last; }
    // What `found` holds, if it was found at this point and nothing could have changed it since.
    [[nodiscard]] const SurfaceHit* current(const Found& found, double lx, double ly) const;

  private:
    static void onUpdate(wl_listener* listener, void* data);
    static void onInput(wl_listener* listener, void* data);

    const SessionState& m_session;
    Found m_last;
    // Counts visual updates and input-only changes anywhere in the scene.
    uint64_t m_sceneUpdates = 0;
    wl_listener m_update{};
    wl_listener m_input{};
  };

} // namespace umbriel
