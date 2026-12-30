#pragma once

#include "core/dirty.h"

struct wlr_scene;
struct wlr_scene_rect;

namespace umbriel {

  class DesktopOutputs;
  class Overlays;

  // What the compositor draws once for the whole desktop rather than per output: the backdrop below everything and the
  // overlays above it. Remembers which of it went stale.
  class DesktopChrome {
  public:
    DesktopChrome(wlr_scene* scene, const DesktopOutputs& outputs, Overlays& overlays);

    DesktopChrome(const DesktopChrome&) = delete;
    DesktopChrome& operator=(const DesktopChrome&) = delete;

    // Records what became stale and schedules a frame on every output; the first output to frame flushes it.
    void markDirty(Dirty what);
    // Rebuilds what markDirty recorded plus the chrome bits an output recorded for itself. Runs after the output's own
    // layer and layout work, since the chrome sits over the result.
    void flush(Dirty fromOutput);

    wlr_scene_rect* backdrop() const { return m_backdrop; }

  private:
    void updateBackdrop();

    wlr_scene* m_scene;
    const DesktopOutputs& m_outputs;
    Overlays& m_overlays;
    // Part of the scene, which destroys it.
    wlr_scene_rect* m_backdrop;
    Dirty m_dirty = Dirty::None;
  };

} // namespace umbriel
