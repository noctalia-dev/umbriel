#pragma once

#include "output/boundary_frames.h"
#include "wlr.h"

#include <span>
#include <vector>

namespace umbriel {

  // One output-management request against the backend. Commits every output together, and on failure puts each one back
  // the way it was. Keeps the committed buffers and masking frames alive, so it must outlive the layout change that
  // follows a successful commit.
  class OutputTransaction {
  public:
    // `loginSession` leaves outputs alone whose own state does not change, to avoid a visible modeset.
    // `maskFrames` covers every configured frame, not only those of outputs joining the layout.
    struct Policy {
      bool loginSession = false;
      bool maskFrames = false;
#ifdef UMBRIEL_HARNESS
      // How many of the next backend commits fail halfway, across transactions. A headless backend never refuses one.
      unsigned* failingCommits = nullptr;
#endif
    };

    OutputTransaction(
        wlr_backend* backend, wlr_output_layout* layout, wlr_output_configuration_v1* request, Policy policy
    );
    ~OutputTransaction();

    OutputTransaction(const OutputTransaction&) = delete;
    OutputTransaction& operator=(const OutputTransaction&) = delete;

    // Whether the backend can take the request. Changes nothing.
    bool test();
    bool commit();
    // True once commit() has handed state to the backend, even if it then failed and rolled back.
    bool attempted() const { return m_attempted; }

  private:
    struct Snapshot {
      wlr_output* output = nullptr;
      bool enabled = false;
      wlr_output_mode* mode = nullptr;
      int width = 0;
      int height = 0;
      int refresh = 0;
      float scale = 1.0F;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
      bool adaptiveSyncSupported = false;
      bool adaptiveSyncEnabled = false;

      static Snapshot of(wlr_output& output);
      void stage(wlr_output_state& state, bool enable) const;
    };

    std::span<wlr_backend_output_state> states() const { return {m_states, m_stateCount}; }
    bool keepSleepingOutputsAsleep();
    bool buildFrames(wlr_output_swapchain_manager& manager, std::span<wlr_backend_output_state> states);
    bool commitFrames(std::span<wlr_backend_output_state> states);
    bool commitToBackend(std::span<wlr_backend_output_state> states);
    // Prepares, builds and commits `states` on swapchains of their own.
    bool commitAlone(std::span<wlr_backend_output_state> states);
    void rollBack();
    bool restoreEnabled(const Snapshot& snapshot);
    bool restoreDormant(const Snapshot& snapshot);

    wlr_backend* m_backend;
    wlr_output_layout* m_layout;
    Policy m_policy;
    wlr_backend_output_state* m_states = nullptr;
    size_t m_stateCount = 0;
    wlr_output_swapchain_manager m_swapchains{};
    bool m_swapchainsFinished = false;
    bool m_attempted = false;
    std::vector<Snapshot> m_snapshots;
    std::vector<BoundaryFrames::Mask> m_frameMasks;
  };

} // namespace umbriel
