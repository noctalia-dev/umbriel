#pragma once

#include <wayland-server-core.h>

namespace umbriel {

  class CloseSnapshots;
  class DesktopOutput;

  // Keeps the renderer's scratch buffers for an output while a closing window's frozen copy is drawn there, and frees
  // them once it has drawn without one.
  class ScratchRetirement {
  public:
    ScratchRetirement(const DesktopOutput& output, const CloseSnapshots& snapshots)
        : m_output(output), m_snapshots(snapshots) {}
    ~ScratchRetirement();

    ScratchRetirement(const ScratchRetirement&) = delete;
    ScratchRetirement& operator=(const ScratchRetirement&) = delete;

    // Whether a frame built now must keep its scratch buffers.
    bool deferred() const;
    // The last snapshot is gone. `drawing` while the output's current frame will report to frameDrawn().
    void request(bool drawing);
    void frameDrawn();
    // A disabled output may never draw again.
    void outputDisabled();

  private:
    void retireWhenIdle();

    const DesktopOutput& m_output;
    const CloseSnapshots& m_snapshots;
    bool m_pending = false;
    wl_event_source* m_idle = nullptr;
  };

} // namespace umbriel
