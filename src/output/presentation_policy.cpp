#include "output/presentation_policy.h"

#include "core/log.h"
#include "core/session_state.h"
#include "output/output_content.h"
#include "output/output_settings.h"
#include "scene/desktop_output.h"
#include "view/view.h"
#include "wlr.h"

#include <format>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");
  } // namespace

  bool presentsAsync(wlr_tearing_control_manager_v1* manager, wlr_surface* root) {
    if (root == nullptr || manager == nullptr) {
      return false;
    }
    struct Context {
      wlr_tearing_control_manager_v1* manager;
      bool async = false;
    } context{.manager = manager};
    // Clients such as Wine present from a subsurface and set the hint there.
    wlr_surface_for_each_surface(
        root,
        [](wlr_surface* candidate, int, int, void* data) {
          auto* context = static_cast<Context*>(data);
          context->async = context->async
              || wlr_tearing_control_manager_v1_surface_hint_from_surface(context->manager, candidate)
                  == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC;
        },
        &context
    );
    return context.async;
  }

  PresentationPolicy::PresentationPolicy(
      DesktopOutput& output, const OutputSettings& settings, const OutputContent& content, const SessionState& session,
      wlr_tearing_control_manager_v1* tearing, std::function<const char*()> visibleOverlay
  )
      : m_output(output), m_settings(settings), m_content(content), m_session(session), m_tearing(tearing),
        m_visibleOverlay(std::move(visibleOverlay)) {}

  bool PresentationPolicy::vrrWanted() const {
    const VrrMode mode = m_settings.vrr();
    const bool fullscreen = mode == VrrMode::FullscreenAny ? m_content.holdsFullscreenAnywhere(m_output)
                                                           : m_content.holdsFullscreen(m_output);

    std::optional<VrrMode> focusedMode;
    bool focusedFullscreen = false;
    if (View* view = m_content.focused(m_output)) {
      focusedMode = view->rules().resolved().vrr;
      focusedFullscreen = view->role().currentFullscreen() || view->role().scheduledFullscreen();
    }
    return effectiveVrrEnabled(mode, fullscreen, focusedMode, focusedFullscreen);
  }

  bool PresentationPolicy::vrrActive() const {
    return m_output.wlr()->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
  }

  void PresentationPolicy::followVrr() {
    // A disabled output picks up VRR from its configured state when it is enabled again.
    if (!m_output.wlr()->adaptive_sync_supported || !m_output.wlr()->enabled) {
      return;
    }
    if (!m_vrrTransition.shouldTry(vrrWanted(), vrrActive())) {
      return;
    }
    // Apply with the next frame commit: a separate commit supersedes the pending page flip, and wlroots then never
    // resolves that frame's presentation feedback, stalling clients that pace on it.
    m_vrrPending = true;
    wlr_output_schedule_frame(m_output.wlr());
  }

  bool PresentationPolicy::tearingEligible(View* view) const {
    return view != nullptr
        && m_content.fullscreenPresenter(m_output) == view
        && tearingEnabled(
               m_settings.allowTearing(), view->rules().resolved().allowTearing,
               presentsAsync(m_tearing, view->role().surface())
        );
  }

  bool PresentationPolicy::tearingRequested() const { return tearingEligible(m_content.fullscreenPresenter(m_output)); }

  void PresentationPolicy::resetTearing() {
    m_tearingFallbackReason.clear();
    m_tearingRecovery.reset();
    wlr_output_schedule_frame(m_output.wlr());
  }

  bool PresentationPolicy::planTearing(bool animating) {
    m_tearingFallbackReason.clear();
    if (!m_settings.allowTearing() || !tearingRequested()) {
      return false;
    }
    if (m_session.hidden()) {
      m_tearingFallbackReason = "session locked";
    } else if (m_content.overviewActive()) {
      m_tearingFallbackReason = "overview active";
    } else if (const char* overlay = m_visibleOverlay(); overlay != nullptr) {
      m_tearingFallbackReason = std::format("{} visible", overlay);
    } else if (animating) {
      m_tearingFallbackReason = "output animation active";
    } else if (m_tearingRecovery.regularCommitPending()) {
      m_tearingFallbackReason = "recovering from failed async commit";
    }
    return m_tearingRecovery.requestTearing(m_tearingFallbackReason.empty());
  }

  void PresentationPolicy::stageVrr(wlr_output_state& state, Flip& flip) {
    m_vrrPending = false;
    const bool wanted = vrrWanted();
    if (!m_vrrTransition.shouldTry(wanted, vrrActive())) {
      return;
    }
    wlr_output_state_set_adaptive_sync_enabled(&state, wanted);
    if (wlr_output_test_state(m_output.wlr(), &state)) {
      flip.vrr = wanted;
      return;
    }
    state.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
    m_vrrTransition.reject(wanted);
    kLog.warn(
        "output '{}': backend rejected {} VRR without a modeset; leaving it {} until the next mode, "
        "configuration, or HDR change",
        m_output.wlr()->name, wanted ? "enabling" : "disabling", wanted ? "off" : "on"
    );
  }

  PresentationPolicy::Flip PresentationPolicy::stage(wlr_output_state& state, bool tearing) {
    Flip flip;
    flip.hasBuffer = (state.committed & WLR_OUTPUT_STATE_BUFFER) != 0;
    if (!flip.hasBuffer) {
      return flip;
    }
    if (m_vrrPending) {
      stageVrr(state, flip);
    }
    // Async page flips cannot change VRR_ENABLED.
    if (!tearing || flip.vrr) {
      return flip;
    }
    state.tearing_page_flip = true;
    flip.tearing = wlr_output_test_state(m_output.wlr(), &state);
    if (!flip.tearing) {
      state.tearing_page_flip = false;
      flip.tearingRejected = true;
      m_tearingRecovery.forceRegularCommit();
      m_tearingFallbackReason = "backend rejected async page flip";
    }
    return flip;
  }

  bool PresentationPolicy::recordFrame(const Flip& flip, bool committed) {
    if (!flip.hasBuffer) {
      return false;
    }
    // A rejected async flip forces the regular commit that ends the recovery it just began.
    const bool wasRecovering = m_tearingRecovery.regularCommitPending() && !flip.tearingRejected;
    m_tearingRecovery.recordCommit(flip.tearing, committed);
    if (!committed) {
      m_vrrPending = m_vrrPending || flip.vrr.has_value();
      if (flip.tearing) {
        m_tearingFallbackReason = "async page flip commit failed";
      } else if (m_tearingRecovery.regularCommitPending()) {
        m_tearingFallbackReason = "regular recovery commit failed";
      }
      return false;
    }
    trackCommit(flip.tearing);
    if (flip.tearing) {
      m_tearingFallbackReason.clear();
    } else if (wasRecovering && !m_tearingRecovery.regularCommitPending()) {
      m_tearingFallbackReason = "recovered with regular page flip";
    }
    if (flip.vrr) {
      kLog.info("output '{}': VRR {}", m_output.wlr()->name, *flip.vrr ? "enabled" : "disabled");
    }
    return flip.vrr.has_value();
  }

  void PresentationPolicy::recordConfigured(bool committed) {
    const bool wasRecovering = m_tearingRecovery.regularCommitPending();
    m_tearingRecovery.recordCommit(false, committed);
    if (!committed) {
      return;
    }
    trackCommit(false);
    if (wasRecovering && !m_tearingRecovery.regularCommitPending()) {
      m_tearingFallbackReason = "recovered with regular page flip";
    }
  }

  void PresentationPolicy::trackCommit(bool tearing) {
    m_lastCommitTearing = tearing;
    m_awaitedCommit = m_output.wlr()->commit_seq;
    m_lastPresented.reset();
    m_lastFlags.reset();
  }

  std::optional<bool> PresentationPolicy::lastVsync() const {
    if (!m_lastFlags || *m_lastFlags == 0) {
      return std::nullopt;
    }
    return (*m_lastFlags & WLR_OUTPUT_PRESENT_VSYNC) != 0;
  }

  bool PresentationPolicy::presented(const wlr_output_event_present& event) {
    if (m_awaitedCommit != event.commit_seq) {
      return false;
    }
    m_awaitedCommit.reset();
    m_lastPresented = event.presented;
    if (event.presented) {
      m_lastFlags = event.flags;
      return true;
    }
    m_lastFlags.reset();
    if (m_lastCommitTearing) {
      m_tearingRecovery.forceRegularCommit();
      m_tearingFallbackReason = "async page flip was not presented";
      wlr_damage_ring_add_whole(&m_output.sceneOutput()->damage_ring);
      if (m_output.framesAllowed()) {
        wlr_output_schedule_frame(m_output.wlr());
      }
    }
    return true;
  }

} // namespace umbriel
