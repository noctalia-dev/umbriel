#pragma once

#include "output/cursor_plane_pace.h"

#include <cstdint>
#include <functional>
#include <optional>

struct wlr_output;

namespace umbriel {

  class DesktopOutput;

  // The hardware cursor of one output: whether it may be used, the damage its moves mean to a recorder, and how long a
  // move can wait for the next game frame under adaptive sync.
  class CursorPlane {
  public:
    // `recorded` tells whether a capture reading separate cursor metadata watches the output. Only that output is
    // paced.
    CursorPlane(const DesktopOutput& output, std::function<bool(const wlr_output*)> recorded);
    ~CursorPlane();

    CursorPlane(const CursorPlane&) = delete;
    CursorPlane& operator=(const CursorPlane&) = delete;

    void applyConfig();
    // Draws the cursor into the frame from now on, whatever the configuration says.
    void forceSoftware();

    // Samples the plane for a frame, damaging what a recorder needs. Returns true only for a move that can wait.
    bool sample();
    // Undoes the last sample: the move was put off and shows up again in the next one.
    void deferSample() { m_last = m_previous; }
    // How long a move may wait for content before it needs a page flip of its own, or 0.
    int deferralMs(uint64_t nowMsec) const { return m_pacing.delayMs(nowMsec); }
    void contentCommitted(bool content, uint64_t nowMsec) { m_pacing.committed(content, nowMsec); }
    void presented(uint64_t whenMsec) { m_pacing.presented(whenMsec); }
    void resetPacing() { m_pacing = {}; }

#ifdef UMBRIEL_HARNESS
    // Harness-only: synthesize the plane sample a headless backend cannot produce.
    void setSampleForTest(const CursorPlaneState& state) { m_testSample = state; }
#endif

  private:
    void setSoftware(bool software);

    const DesktopOutput& m_output;
    std::function<bool(const wlr_output*)> m_recorded;
    bool m_software = false;
    CursorPlaneState m_last{};
    CursorPlaneState m_previous{};
    VrrCursorPacing m_pacing;
#ifdef UMBRIEL_HARNESS
    std::optional<CursorPlaneState> m_testSample;
#endif
  };

} // namespace umbriel
