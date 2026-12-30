#include "output/output.h"

#include "core/animation_clock.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "core/session_context.h"
#include "core/session_state.h"
#include "core/tracy.h"
#include "output/desktop_frame.h"
#include "output/frame_schedule.h"
#include "output/greeter_layout.h"
#include "output/render_device.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/scene_roots.h"
#include "wlr.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <cstdlib>
#include <ctime>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");
  } // namespace

  Output::Output(
      const SceneContext& scene, const SessionContext& session, DesktopFrame& desktop, const OutputBackend& backend,
      OutputHooks hooks, wlr_output* output
  )
      : DesktopOutput(scene, session.state, output), m_scene(scene), m_session(session.state), m_desktop(desktop),
        m_backend(backend), m_hooks(std::move(hooks)), m_settings(*this, scene.outputs, session.state),
        m_color(*this, m_settings, desktop.content(), backend),
        m_presentation(
            *this, m_settings, desktop.content(), session.state, backend.tearing,
            [this] { return m_hooks.visibleOverlay(); }
        ),
        m_scanout(*this, session.events),
        m_cursorPlane(*this, [this](const wlr_output* recorded) { return m_hooks.cursorRecorded(recorded); }),
        m_retry(*this), m_recovery(
                            *this,
                            {
                                .cutPower = [this] { return cutPower(); },
                                .restorePower = [this] { return restorePower(); },
                                .rebuildRenderer = [this] { m_hooks.rebuildRenderer(); },
                            }
                        ),
        m_configured(
            *this, m_settings, m_color, m_presentation, backend.device,
            [this](const wlr_output_state& state, bool stageGeometry) {
              return commitConfiguredFrame(state, stageGeometry);
            }
        ),
        m_boundary(*this, scene.roots, session.state, backend.handoff), m_scratch(*this, scene.closeSnapshots),
        m_zoom(*this), m_captures(*this, scene.effects, m_zoom) {
    setHooks({
        .fullFrame = [this] { refreshFrame(); },
        .colorChanged = [this] { m_color.follow(); },
        .presentationChanged =
            [this] {
              m_presentation.followVrr();
              m_color.follow();
            },
        .topLayerSettled = [this] { m_desktop.topLayerSettled(*this); },
        .arrangeLayers =
            [this] {
              m_boundary.placeStartupFrame();
              m_desktop.arrangeLayers(*this);
            },
        .framesAllowed = [this] { return outputFrameAllowed(m_session.stopping(), m_backend.session); },
        .framesStalled = [this] { return m_retry.stalled(); },
    });
    m_backend.device.initOutput(*wlr());
    // Create the scene output before the initial configuration so startup and
    // resume modesets carry rendered content instead of wlroots' empty buffer.
    setSceneOutput(wlr_scene_output_create(scene.roots.scene(), wlr()));
    if (sceneOutput() == nullptr) {
      kLog.error("output '{}': failed to create scene output", wlr()->name);
      std::abort();
    }
    m_scene.clock.add(&m_zoom);

    m_frame.notify = onFrame;
    wl_signal_add(&wlr()->events.frame, &m_frame);
    m_requestState.notify = onRequestState;
    wl_signal_add(&wlr()->events.request_state, &m_requestState);
    m_present.notify = onPresent;
    wl_signal_add(&wlr()->events.present, &m_present);
    m_destroy.notify = onDestroy;
    wl_signal_add(&wlr()->events.destroy, &m_destroy);
  }

  Output::~Output() {
    m_scene.clock.remove(&m_zoom);
    if (m_frame.link.next != nullptr) {
      wl_list_remove(&m_frame.link);
      wl_list_remove(&m_requestState.link);
      wl_list_remove(&m_present.link);
      wl_list_remove(&m_destroy.link);
    }
  }

  void Output::start(bool enabled, const GreeterHead* greeter) {
    applyDirectScanoutConfig();
    m_boundary.start();
    m_cursorPlane.applyConfig();
    setDesktopEnabled(enabled);
    if (enabled && greeter != nullptr && greeter->deferFirstFrame(*wlr(), m_settings.position())) {
      m_boundary.awaitLayout();
    } else if (applyConfigured(true) == ConfiguredState::Result::Failed) {
      // Do not advertise a logical output whose initial backend enable failed.
      // Keeping it disabled lets a later output-enable action retry the commit.
      setDesktopEnabled(false);
    }
    m_color.syncScene();
    if (desktopEnabled()) {
      m_settings.joinLayout();
      bindToLayout();
    }
    createTrees();
    arrangeLayers();
  }

  void Output::finishGreeterLayout(bool applied) {
    if (m_boundary.awaitingLayout()) {
      if (!applied && !applySettings()) {
        kLog.warn("output '{}': could not apply automatic login mode", wlr()->name);
      }
      if (desktopEnabled()) {
        wlr_output_schedule_frame(wlr());
      }
    }
    m_boundary.layoutSettled();
    m_boundary.placeStartupFrame();
  }

  void Output::applyDirectScanoutConfig() {
    wlr_scene_output_set_direct_scanout_enabled(sceneOutput(), m_settings.directScanout());
  }

  void Output::refreshFrame() {
    m_cursorPlane.resetPacing();
    wlr_damage_ring_add_whole(&sceneOutput()->damage_ring);
    wlr_output_schedule_frame(wlr());
  }

  void Output::stageReveal(wlr_scene_output_state_options& options) const { m_desktop.stageReveal(*this, options); }

  void Output::abandonReveal() { m_desktop.abandonReveal(*this); }

  ConfiguredState::Result Output::applyConfigured(bool stageGeometry) {
    if (m_session.stopping()) {
      return ConfiguredState::Result::Failed;
    }
    abandonReveal();
    const ConfiguredState::Result result = m_configured.apply(stageGeometry);
    if (result == ConfiguredState::Result::Committed && !wlr()->enabled) {
      m_scratch.outputDisabled();
    }
    return result;
  }

  bool Output::applySettings() {
    const OutputSettings::Rollback* rollback = m_settings.rollback();
    m_color.resetRuntimeSdrWhite(rollback != nullptr ? rollback->sdrWhite : std::nullopt);
    const bool previousDesktopEnabled = desktopEnabled();
    const bool previousDpmsOff = dpmsOff();
    setDesktopEnabled(m_settings.enabled());
    if (rollback != nullptr) {
      setDpmsOff(rollback->dpmsOff);
    } else if (desktopEnabled() != previousDesktopEnabled) {
      // Logical disablement subsumes DPMS. A later logical enable must power
      // the connector on instead of reviving it in a stale DPMS-off state.
      setDpmsOff(false);
    }
    m_color.chooseHdrOwner();
    if (applyConfigured(true) == ConfiguredState::Result::Failed) {
      setDesktopEnabled(previousDesktopEnabled);
      setDpmsOff(previousDpmsOff);
      return false;
    }
    if (desktopEnabled()) {
      m_settings.joinLayout();
      bindToLayout();
    } else {
      leaveLayout();
    }
    effects().apply();
    markDirty(Dirty::LayerArrange | Dirty::Banner);
    m_hooks.stateChanged(*this);
    wlr_output_schedule_frame(wlr());
    return true;
  }

  bool Output::setPowered(bool powered) {
    if (!desktopEnabled()) {
      return false;
    }
    if (powerSettled(powered)) {
      return true;
    }
    if (powered) {
      setDpmsOff(false);
      if (!restorePower()) {
        return false;
      }
      m_recovery.reset();
      return true;
    }
    setDpmsOff(true);
    if (applyConfigured(true) == ConfiguredState::Result::Failed) {
      setDpmsOff(false);
      return false;
    }
    m_recovery.reset();
    effects().apply();
    m_hooks.stateChanged(*this);
    return true;
  }

  bool Output::cutPower() {
#ifdef UMBRIEL_HARNESS
    m_frameFailures = 0;
#endif
    if (!wlr()->enabled) {
      return true;
    }
    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, false);
    const bool cut = wlr_output_commit_state(wlr(), &state);
    wlr_output_state_finish(&state);
    if (cut) {
      m_scratch.outputDisabled();
    } else {
      kLog.error("output '{}': failed to disable output for recovery", wlr()->name);
    }
    return cut;
  }

  bool Output::restorePower() {
    m_presentation.resetTearing();
    if (applyConfigured(true) == ConfiguredState::Result::Failed) {
      kLog.error("output '{}': failed to restore output", wlr()->name);
      m_recovery.restoreFailed();
      return false;
    }
    m_retry.succeeded();
    m_recovery.restored();
    effects().apply();
    m_color.reloadGamma();
    markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
    refreshFrame();
    m_hooks.stateChanged(*this);
    return true;
  }

#ifdef UMBRIEL_HARNESS
  void Output::failFramesForTest(unsigned count) {
    m_frameFailures = count;
    refreshFrame();
  }
#endif

  void Output::adoptEnabled(bool enabled) {
    const bool wasEnabled = desktopEnabled();
    setDesktopEnabled(enabled);
    if (!enabled) {
      m_scratch.outputDisabled();
    }
    if (!enabled || !wasEnabled) {
      // A logical disable is not a pending DPMS request. Re-enabling through
      // output management must therefore bring the connector up.
      setDpmsOff(false);
    }
  }

  void Output::adoptLayout(int x, int y) {
    if (desktopEnabled()) {
      placeInLayout(x, y);
    } else {
      leaveLayout();
    }
    effects().apply();
    m_color.modeChanged();
    markDirty(Dirty::LayerArrange);
    kLog.info(
        "output '{}': {} by output management, power {}", wlr()->name, desktopEnabled() ? "enabled" : "disabled",
        wlr()->enabled ? "on" : "off"
    );
    m_hooks.stateChanged(*this);
  }

  void Output::applyMode(int width, int height, int refreshMHz) {
    if (width <= 0 || height <= 0) {
      return;
    }
    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_custom_mode(&state, width, height, refreshMHz);
    if (!wlr_output_commit_state(wlr(), &state)) {
      wlr_log(WLR_ERROR, "failed to commit output mode %dx%d for '%s'", width, height, wlr()->name);
    } else {
      m_presentation.retryVrr();
      m_color.customModeChanged();
    }
    wlr_output_state_finish(&state);
    backendModeChanged();
    wlr_output_schedule_frame(wlr());
  }

  void Output::backendModeChanged() {
    markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
    m_hooks.stateChanged(*this);
  }

  void Output::applyDeferredMode() {
    if (const std::optional<Mode> mode = std::exchange(m_deferredMode, std::nullopt)) {
      applyMode(mode->width, mode->height, mode->refreshMHz);
    }
  }

  RenderedStateCommitResult Output::commitConfiguredFrame(const wlr_output_state& state, bool stageGeometry) {
    const bool hdr = state.image_description != nullptr;
    m_color.composeFor(hdr);
    wlr_damage_ring_add_whole(&sceneOutput()->damage_ring);
    // The cache may need a new size, format or SDR curve; re-render it in this frame.
    markBlurBackgroundDirty();

    wlr_output_state frameState{};
    wlr_output_state_init(&frameState);
    if (!wlr_output_state_copy(&frameState, &state)) {
      wlr_output_state_finish(&frameState);
      return RenderedStateCommitResult::BuildFailed;
    }

    BoundaryFrames::Mask mask;
    const bool unbound = wlr_output_layout_get(m_scene.outputs.layout(), wlr()) == nullptr;
    if (stageGeometry && (m_session.hidden() || unbound)) {
      // An unbound scene output still samples the scene origin, and a
      // locked geometry change can outgrow the permanent blank until the
      // layout callback resizes it. Render this configured frame through
      // a temporary opaque mask so neither path exposes unrelated content.
      mask = m_boundary.mask(frameState);
      if (mask == nullptr) {
        wlr_output_state_finish(&frameState);
        return RenderedStateCommitResult::BuildFailed;
      }
    }

    wlr_scene_output_state_options options{};
    options.defer_scratch_retirement = m_scratch.deferred();
    options.color_transform = m_color.sdrTransform(hdr);
    m_captures.stage(options, hdr);
    const RenderedStateCommitResult result = commitRenderedState(
        frameState,
        [&](wlr_output_state& pending) { return wlr_scene_output_build_state(sceneOutput(), &pending, &options); },
        [&](const wlr_output_state& pending) {
#ifdef UMBRIEL_HARNESS
          if (takeRefusalForTest()) {
            return false;
          }
#endif
          ScanoutObserver::SceneCommit observation(m_scanout, pending);
          return wlr_output_commit_state(wlr(), &pending);
        }
    );
    mask.reset();
    wlr_output_state_finish(&frameState);
    if (result == RenderedStateCommitResult::MissingBuffer) {
      kLog.error("output '{}': configured scene state has no buffer", wlr()->name);
    }
    if (result == RenderedStateCommitResult::Committed || result == RenderedStateCommitResult::CommitFailed) {
      m_presentation.recordConfigured(result == RenderedStateCommitResult::Committed);
    }
    if (result == RenderedStateCommitResult::Committed) {
      m_hooks.committed(*this, wlr()->commit_seq);
    }
    return result;
  }

  void Output::onFrame(wl_listener* listener, void* /*data*/) {
    Output* self;
    self = wl_container_of(listener, self, m_frame);
    self->handleFrame();
  }

  void Output::onRequestState(wl_listener* listener, void* data) {
    Output* self;
    self = wl_container_of(listener, self, m_requestState);
    self->handleRequestState(data);
  }

  void Output::onPresent(wl_listener* listener, void* data) {
    Output* self;
    self = wl_container_of(listener, self, m_present);
    self->handlePresent(data);
  }

  void Output::onDestroy(wl_listener* listener, void* /*data*/) {
    Output* self;
    self = wl_container_of(listener, self, m_destroy);
    self->handleDestroy();
  }

  void Output::handleFrame() {
    UMBRIEL_ZONE("Output::handleFrame");
    // A failed DRM commit can immediately queue another frame after logind revokes device access. Stop before that
    // retry loop can keep the final event-loop dispatch alive. A null session belongs to a nested or headless backend
    // and remains renderable.
    if (!framesAllowed()) {
      return;
    }
    if (m_hooks.handingOver()) {
      (void)advanceHandoff();
      return;
    }
    if (m_boundary.awaitingLayout()) {
      return;
    }
    const EffectRegistry::FrameScope frameScope(m_scene.effects);
    m_retry.frameBegan();
    m_handlingFrame = true;
    effects().enterFrame();

    m_desktop.flush(*this);
    applyDeferredMode();
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    FramePlan plan{
        .nowMsec = static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000
    };
    plan.effects = effects().beginFrame(plan.nowMsec);
    // Sample animations on this output's vblank cadence rather than when the frame event got dispatched, so event-loop
    // latency and other outputs' rendering do not make motion steps uneven.
    m_scene.clock.tick(latestVblankMsec(m_scene.clock));
    if (m_boundary.startupFrameShown()) {
      if (m_session.login()) {
        m_boundary.liftAbove(*m_hooks.lockBlank());
      } else if (m_desktop.content().backgroundCovered(*this)) {
        m_boundary.clearStartupFrame();
      }
    }
    effects().refresh(plan.effects);
    m_desktop.refresh(*this, plan.effects.stamped);

    // A direct-scanned fullscreen client may stop submitting as soon as it loses focus. On VRR outputs that can leave
    // the first workspace-switch frame waiting on the old client, so the compositor never gets a vblank to advance the
    // slide. Keep animated outputs on the render path until their final composed frame has settled.
    plan.animating = m_scene.clock.activeFor(this);
    m_captures.setAnimating(plan.animating);
    // Keep preferred color descriptions current as output membership and policy change.
    m_color.publishDescriptions();
    plan.tearing = m_presentation.planTearing(plan.animating);

    if (wlr()->width <= 0 || wlr()->height <= 0) {
      // Output not configured yet; no clients can be presenting on it either.
      effects().endFrame(plan.nowMsec, true);
      m_handlingFrame = false;
      return;
    }

    const FrameResult result = drawFrame(plan);
    // Screencopy drops its lock inside the commit; image-copy sessions ask for the release frame when they end.
    m_captures.releaseUnused();
    // A request_state that arrived mid-commit is applied now that we're out of it.
    applyDeferredMode();
    followUp(plan, result == FrameResult::Failed);
    m_handlingFrame = false;

    // An ordinary frame must dispatch frame callbacks even without damage or after a failed commit:
    // clients can block on wl_surface.frame before submitting their next buffer. Only a deferred
    // cursor update has a guaranteed replacement frame and can postpone these callbacks.
    if (result == FrameResult::CursorDeferred) {
      return;
    }
    m_hooks.frameHandled(*this);
    wlr_scene_output_send_frame_done(sceneOutput(), &now);
  }

  Output::FrameResult Output::drawFrame(const FramePlan& plan) {
#ifdef UMBRIEL_HARNESS
    if (m_frameFailures > 0) {
      --m_frameFailures;
      return FrameResult::Failed;
    }
#endif
    // Capture may turn a hardware plane transition into real scene damage.
    const bool cursorMoved = m_cursorPlane.sample();
    const bool redraw = wlr_scene_output_needs_redraw(sceneOutput());
    const bool sceneChanged = wlr()->needs_frame || redraw;
    if (sceneChanged) {
      m_hooks.sceneChanging(*this);
    }
    // HDR transitions and page-flip-deferred applies both run at the frame boundary
    // after the previous flip has completed.
    const std::optional<bool> deferred = m_configured.takeDeferred();
    if (deferred || m_color.transitionPending()) {
      const bool stageGeometry = deferred.value_or(false);
      m_committingFrame = true;
      const ConfiguredState::Result result = applyConfigured(stageGeometry);
      m_committingFrame = false;
      if (result == ConfiguredState::Result::Failed) {
        return FrameResult::Failed;
      }
      if (result == ConfiguredState::Result::Committed) {
        effects().drawn(plan.effects);
      }
      if (stageGeometry) {
        markDirty(Dirty::LayerArrange | Dirty::Banner);
      }
      m_hooks.advertisedChanged();
      return FrameResult::Settled;
    }
    if (cursorMoved && sceneChanged && !redraw && deferCursorMove(plan)) {
      m_cursorPlane.deferSample();
      return FrameResult::CursorDeferred;
    }
    if (!sceneChanged && !m_color.gammaPending() && !m_presentation.vrrPending()) {
      return FrameResult::Settled;
    }
    m_committingFrame = true;
    const bool committed = renderFrame(plan, redraw);
    m_committingFrame = false;
    if (!committed) {
      return FrameResult::Failed;
    }
    effects().drawn(plan.effects);
    return FrameResult::Settled;
  }

  // An extra flip just to move the cursor restarts the VRR interval and delays the next game frame. Leave needs_frame
  // set: scene damage schedules its own frame even with a pending cursor update. The retry timer flushes the latest
  // position if the client stalls; any earlier frame cancels it.
  bool Output::deferCursorMove(const FramePlan& plan) const {
    if (!fullscreenAboveTopLayer()
        || !m_presentation.vrrActive()
        || m_color.gammaPending()
        || m_presentation.vrrPending()
        || plan.animating
        || plan.effects.advances
        || plan.tearing
        || m_captures.active()
        || m_captures.excluded()
        || m_presentation.recovering()
        || m_retry.failing()
        || m_session.hidden()) {
      return false;
    }
    const int delay = m_cursorPlane.deferralMs(plan.nowMsec);
    return delay > 0 && m_retry.requestFrameIn(delay);
  }

  bool Output::renderFrame(const FramePlan& plan, bool redraw) {
    UMBRIEL_ZONE("Output::render");
    const bool fullscreenVrr = fullscreenAboveTopLayer() && m_presentation.vrrActive();
    wlr_scene_output_state_options options{};
    options.defer_scratch_retirement = m_scratch.deferred();
    options.color_transform = m_color.sdrTransform();
    m_captures.stage(options, m_color.hdrActive());
    stageReveal(options);

    wlr_output_state state{};
    wlr_output_state_init(&state);
    bool built = false;
    {
      UMBRIEL_ZONE("Output::buildState");
      built = wlr_scene_output_build_state(sceneOutput(), &state, &options);
    }
    if (!built) {
      if (options.require_animation_success) {
        // Reject the incomplete frame and resume native slide at the same progress.
        abandonReveal();
      }
      wlr_output_state_finish(&state);
      return false;
    }

    const bool gammaStaged = m_color.gammaPending() && m_color.stageGamma(state);
    const PresentationPolicy::Flip flip = m_presentation.stage(state, plan.tearing);
    bool committed = false;
    {
      UMBRIEL_ZONE("Output::commitState");
      ScanoutObserver::SceneCommit observation(m_scanout, state);
      committed = wlr_output_commit_state(wlr(), &state);
    }
    wlr_output_state_finish(&state);

    if (m_presentation.recordFrame(flip, committed)) {
      m_hooks.advertisedChanged();
    }
    if (committed && gammaStaged) {
      m_color.gammaUploaded();
    }
    if (committed && flip.hasBuffer) {
      if (fullscreenVrr) {
        m_cursorPlane.contentCommitted(redraw, plan.nowMsec);
      } else {
        m_cursorPlane.resetPacing();
      }
      m_hooks.committed(*this, wlr()->commit_seq);
    }
    return committed;
  }

  void Output::followUp(const FramePlan& plan, bool failed) {
    if (failed && wlr()->idle_frame != nullptr) {
      // Damage, animation, or deferred output work can schedule another idle frame while this frame callback is still
      // running. Remove it before arming the timer, otherwise the idle dispatcher can still recurse without returning
      // to signals.
      wl_event_source_remove(wlr()->idle_frame);
      wlr()->idle_frame = nullptr;
    }
    if (!failed) {
      m_retry.succeeded();
      m_scratch.frameDrawn();
    }

    // A failed commit has no vblank to pace an immediate retry. Defer it so event-loop signal and session sources get
    // dispatched first. This also replaces animation scheduling for the failed frame, otherwise the animation path
    // would recreate the same immediate retry loop.
    switch (outputFrameFollowup(m_session.stopping(), m_backend.session, failed, plan.animating)) {
    case OutputFrameFollowup::Schedule:
      wlr_output_schedule_frame(wlr());
      break;
    case OutputFrameFollowup::RetryDelayed:
      switch (m_retry.failed()) {
      case FrameRetry::Outcome::Retrying:
        break;
      case FrameRetry::Outcome::NeedsModeset:
        m_configured.applyWithNextFrame();
        break;
      case FrameRetry::Outcome::Stalled:
        // A greeter must not wait for a display that shows nothing.
        if (m_session.login()) {
          m_hooks.stateChanged(*this);
        }
        break;
      }
      if (m_retry.stalled()) {
        m_recovery.stalled();
      }
      break;
    case OutputFrameFollowup::None:
      break;
    }
    effects().endFrame(plan.nowMsec, failed);
  }

  void Output::handleRequestState(void* data) {
    if (m_session.stopping()) {
      return;
    }
    const wlr_output_state& state = *static_cast<wlr_output_event_request_state*>(data)->state;

    // Parent configure can arrive while we are flushing a frame commit. Applying a
    // mode change mid-frame makes the wayland backend reject the primary buffer.
    if (m_committingFrame
        && (state.committed & WLR_OUTPUT_STATE_MODE) != 0
        && state.mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM) {
      m_deferredMode = {
          .width = state.custom_mode.width, .height = state.custom_mode.height, .refreshMHz = state.custom_mode.refresh
      };
      return;
    }

    if (!wlr_output_commit_state(wlr(), &state)) {
      wlr_log(WLR_ERROR, "failed to commit requested output state for '%s'", wlr()->name);
      return;
    }
    if ((state.committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED)) != 0) {
      m_presentation.retryVrr();
      m_color.modeChanged();
      backendModeChanged();
    }
    wlr_output_schedule_frame(wlr());
  }

  bool Output::advanceHandoff() {
    if (m_boundary.handoffDue()) {
      // Never leave a scanned-out client buffer, an effect or a cursor on the final frame.
      m_cursorPlane.forceSoftware();
      m_boundary.drawHandoff(m_backend.device.renderer(), m_color.hdrActive());
    }
    return m_boundary.handoffSettled();
  }

  void Output::handlePresent(void* data) {
    const auto& event = *static_cast<const wlr_output_event_present*>(data);
    m_boundary.presented(event);
    if (m_session.stopping()) {
      return;
    }
    m_plot.record(wlr()->name, event);
    if (event.presented) {
      const bool fixedRefresh = event.refresh > 0 && !m_presentation.vrrActive();
      recordPresentation(
          fixedRefresh
              ? static_cast<uint64_t>(event.when.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(event.when.tv_nsec)
              : 0,
          fixedRefresh ? static_cast<uint64_t>(event.refresh) : 0
      );
    }
    m_hooks.presented(*this, event.commit_seq, event.presented);
    if (m_presentation.presented(event) && event.presented) {
      m_cursorPlane.presented(
          static_cast<uint64_t>(event.when.tv_sec) * 1000 + static_cast<uint64_t>(event.when.tv_nsec) / 1'000'000
      );
    }
  }

  void Output::handleDestroy() {
    // The backend may still report the output as enabled during its destroy signal.
    disconnect();
    for (wl_listener* listener : {&m_frame, &m_requestState, &m_present, &m_destroy}) {
      wl_list_remove(&listener->link);
      listener->link.next = nullptr;
    }
    m_hooks.destroyed(*this);
  }

} // namespace umbriel
