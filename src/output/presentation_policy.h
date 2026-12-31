#pragma once

#include "output/frame_schedule.h"
#include "output/vrr_transition.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

struct wlr_output_event_present;
struct wlr_output_state;
struct wlr_surface;
struct wlr_tearing_control_manager_v1;

namespace umbriel {

  class DesktopOutput;
  class OutputContent;
  class OutputSettings;
  class SessionState;
  class View;

  // True when any surface in the tree, subsurfaces included, carries the async tearing-control hint.
  bool presentsAsync(wlr_tearing_control_manager_v1* manager, wlr_surface* root);

  // How one output's frames reach the screen: with adaptive sync or without, tearing or on the vblank, and what became
  // of the last one.
  class PresentationPolicy {
  public:
    // What one frame commit asks of the page flip.
    struct Flip {
      std::optional<bool> vrr; // the adaptive sync state it switches to
      bool tearing = false;
      bool tearingRejected = false;
      bool hasBuffer = false;
    };

    PresentationPolicy(
        DesktopOutput& output, const OutputSettings& settings, const OutputContent& content,
        const SessionState& session, wlr_tearing_control_manager_v1* tearing,
        std::function<const char*()> visibleOverlay
    );

    PresentationPolicy(const PresentationPolicy&) = delete;
    PresentationPolicy& operator=(const PresentationPolicy&) = delete;

    bool vrrWanted() const;
    bool vrrActive() const;
    // Re-evaluates adaptive sync after a window or workspace changes. A change rides the next frame commit.
    void followVrr();
    bool vrrPending() const { return m_vrrPending; }
    // A new mode, configuration, or HDR state may let a frame commit switch VRR where it was rejected before.
    void retryVrr() { m_vrrTransition.reset(); }

    bool tearingEligible(View* view) const;
    bool tearingRequested() const;
    const std::string& tearingFallbackReason() const { return m_tearingFallbackReason; }
    void resetTearing();
    // Whether this frame should tear. Records why not when the policy would have it.
    [[nodiscard]] bool planTearing(bool animating);
    // The next commit must be a regular page flip.
    bool recovering() const { return m_tearingRecovery.regularCommitPending(); }

    // Adds what the frame asks of its page flip to a built state, leaving out what the backend rejects.
    [[nodiscard]] Flip stage(wlr_output_state& state, bool tearing);
    // Returns whether the flip switched adaptive sync.
    bool recordFrame(const Flip& flip, bool committed);
    void recordConfigured(bool committed);

    bool lastCommitTearing() const { return m_lastCommitTearing; }
    const std::optional<uint32_t>& lastFlags() const { return m_lastFlags; }
    const std::optional<bool>& lastPresented() const { return m_lastPresented; }
    std::optional<bool> lastVsync() const;
    // Correlates the backend's feedback with the last commit. Returns whether it was that commit's.
    bool presented(const wlr_output_event_present& event);

  private:
    void trackCommit(bool tearing);
    void stageVrr(wlr_output_state& state, Flip& flip);

    DesktopOutput& m_output;
    const OutputSettings& m_settings;
    const OutputContent& m_content;
    const SessionState& m_session;
    wlr_tearing_control_manager_v1* m_tearing;
    std::function<const char*()> m_visibleOverlay;
    VrrTransition m_vrrTransition;
    bool m_vrrPending = false; // a change waiting for the next frame commit
    TearingCommitRecovery m_tearingRecovery;
    std::string m_tearingFallbackReason;
    bool m_lastCommitTearing = false;
    std::optional<uint32_t> m_awaitedCommit; // the commit whose presentation has not been reported
    std::optional<bool> m_lastPresented;
    std::optional<uint32_t> m_lastFlags;
  };

} // namespace umbriel
