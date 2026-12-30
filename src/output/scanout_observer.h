#pragma once

#include "output/direct_scanout.h"
#include "output/scanout_surface.h"

#include <cstdint>
#include <wayland-server-core.h>

struct wlr_buffer;
struct wlr_output_state;

namespace umbriel {

  class DesktopOutput;
  class StateEvents;

  // Which client buffer the output scans out, as the backend accepts it, and the settled state that is reported.
  class ScanoutObserver {
  public:
    // Observe only the scene state submitted by this attempt. Commit events also cover successful child commits
    // when a grouped output transaction later fails on another backend.
    class SceneCommit {
    public:
      SceneCommit(ScanoutObserver& observer, const wlr_output_state& state);
      ~SceneCommit();
      SceneCommit(const SceneCommit&) = delete;
      SceneCommit& operator=(const SceneCommit&) = delete;

    private:
      static void onCommit(wl_listener* listener, void* data);
      ScanoutObserver& m_observer;
      wlr_buffer* m_buffer = nullptr;
      DirectScanoutState m_state;
      ScanoutSurface m_surface;
      wl_listener m_commit{};
    };

    ScanoutObserver(const DesktopOutput& output, const StateEvents& events);
    ~ScanoutObserver();

    ScanoutObserver(const ScanoutObserver&) = delete;
    ScanoutObserver& operator=(const ScanoutObserver&) = delete;

    // The latest scene buffer accepted by the backend, independently of the log's settling interval.
    const DirectScanoutTracker& tracker() const { return m_tracker; }

  private:
    static int onSettled(void* data);
    DirectScanoutState built(ScanoutSurface& candidate) const;
    void record(const DirectScanoutState& state, uint32_t commitSeq);

    const DesktopOutput& m_output;
    const StateEvents& m_events;
    DirectScanoutTracker m_tracker;
    ScanoutSurface m_surface;
    wl_event_source* m_settleTimer;
  };

} // namespace umbriel
