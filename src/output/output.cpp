#include "output/output.h"

#include "config/config.h"
#include "config/resolve.h"
#include "core/log.h"
#include "core/tracy.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "lock/session_lock.h"
#include "output/colorimetry.h"
#include "output/cursor_plane_pace.h"
#include "output/format_sequence.h"
#include "output/frame_schedule.h"
#include "output/gamma_transition.h"
#include "output/greeter_layout.h"
#include "output/hdr_format.h"
#include "output/hdr_metadata.h"
#include "output/identity.h"
#include "output/mode_selection.h"
#include "output/output_zoom.h"
#include "output/rendered_state_commit.h"
#include "output/sdr_format.h"
#include "overview/overview.h"
#include "scene/node.h"
#include "server/color_manager.h"
#include "server/ipc.h"
#include "server/overlays.h"
#include "server/server.h"
#include "server/shell_material.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <umbrielfx/render/icc.h>

extern "C" {
#include <umbrielfx/render/effect.h>
#if UMBRIEL_HAS_DRM_BACKEND
#include <wlr/backend/drm.h>
#endif
#include <wlr/util/transform.h>
}

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <format>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef TRACY_ENABLE
#include <set>
#endif

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    uint64_t monotonicNowMsec() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    }

    // Only inputs read by this screen program can cause damage. An empty but
    // present snapshot still matters to a shader reading feed availability.
    std::optional<LiveEffectUniforms>
    screenLiveUniforms(const LiveEffectUniforms* live, const fx_effect_shader* screen) {
      if (live == nullptr || screen == nullptr) {
        return std::nullopt;
      }
      LiveEffectUniforms result{.output = live->output};
      for (size_t i = 0; i < live->count; ++i) {
        if (fx_effect_shader_reads(screen, live->uniforms[i].name)) {
          result.uniforms[result.count++] = live->uniforms[i];
        }
      }
      if (result.count == 0 && !fx_effect_shader_reads(screen, "umbriel_live_available")) {
        return std::nullopt;
      }
      return result;
    }

    std::string_view directScanoutReason(wlr_scene_direct_scanout_status status) {
      switch (status) {
      case WLR_SCENE_DIRECT_SCANOUT_ACTIVE:
        return "";
      case WLR_SCENE_DIRECT_SCANOUT_DISABLED:
        return "disabled";
      case WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE:
        return "no_candidate";
      case WLR_SCENE_DIRECT_SCANOUT_COMPOSITED:
        return "composited";
      case WLR_SCENE_DIRECT_SCANOUT_EFFECTS:
        return "effects";
      case WLR_SCENE_DIRECT_SCANOUT_COLOR:
        return "color_conversion";
      case WLR_SCENE_DIRECT_SCANOUT_CAPTURE:
        return "capture";
      case WLR_SCENE_DIRECT_SCANOUT_CROPPED:
        return "cropped";
      case WLR_SCENE_DIRECT_SCANOUT_TRANSFORM:
        return "transform";
      case WLR_SCENE_DIRECT_SCANOUT_MODESET:
        return "modeset";
      case WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED:
        return "render_locked";
      case WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR:
        return "software_cursor";
      case WLR_SCENE_DIRECT_SCANOUT_REJECTED:
        return "rejected";
      case WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE:
        return "debug_damage";
      }
      return "unknown";
    }

    struct OutputFrameScope {
      explicit OutputFrameScope(Server& owner) : server(owner) { server.beginOutputFrame(); }
      ~OutputFrameScope() { server.endOutputFrame(); }
      Server& server;
    };

    wlr_box
    pendingSceneBox(const wlr_output& output, const wlr_output_state& state, const wlr_scene_output& sceneOutput) {
      int width = output.width;
      int height = output.height;
      if ((state.committed & WLR_OUTPUT_STATE_MODE) != 0) {
        if (state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED && state.mode != nullptr) {
          width = state.mode->width;
          height = state.mode->height;
        } else if (state.mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM) {
          width = state.custom_mode.width;
          height = state.custom_mode.height;
        }
      }

      const wl_output_transform transform =
          (state.committed & WLR_OUTPUT_STATE_TRANSFORM) != 0 ? state.transform : output.transform;
      wlr_output_transform_coords(transform, &width, &height);
      const float scale = (state.committed & WLR_OUTPUT_STATE_SCALE) != 0 ? state.scale : output.scale;
      if (scale > 0.0F) {
        width = static_cast<int>(std::ceil(static_cast<double>(width) / scale));
        height = static_cast<int>(std::ceil(static_cast<double>(height) / scale));
      }
      return {.x = sceneOutput.x, .y = sceneOutput.y, .width = width, .height = height};
    }

    // Nested outputs take their size from the host and stage no mode.
    struct ConfiguredModeChoice {
      std::optional<OutputMode> spec;
      wlr_output_mode* mode = nullptr;
      bool custom = false;
    };

    ConfiguredModeChoice chooseConfiguredMode(wlr_output* output, const OutputRule* rule, bool login) {
      ConfiguredModeChoice choice;
      if (wlr_output_is_wl(output)) {
        return choice;
      }
      if (rule != nullptr && rule->mode) {
        choice.spec = rule->mode;
        choice.mode = selectOutputMode(output, *rule->mode);
        choice.custom = choice.mode == nullptr && rule->mode->target == OutputModeTarget::None;
      } else if (login) {
        choice.mode = loginOutputMode(output);
        // Keep the preferred mode as a fallback if the backend rejects the inherited timing.
        if (choice.mode != nullptr && choice.mode != wlr_output_preferred_mode(output)) {
          choice.spec = OutputMode{choice.mode->width, choice.mode->height, choice.mode->refresh};
        }
      } else {
        choice.mode = wlr_output_preferred_mode(output);
      }
      return choice;
    }

    // Staging any mode, even the live one, makes wlroots request ALLOW_MODESET, which makes the display resync.
    wlr_output_mode* keepLiveModeOrStage(wlr_output_state& state, const wlr_output& output, wlr_output_mode* mode) {
      if (!liveModeMatches(output, mode)) {
        wlr_output_state_set_mode(&state, mode);
        return nullptr;
      }
      kLog.info("output '{}': keeping live mode {}x{}@{}mHz", output.name, mode->width, mode->height, mode->refresh);
      return mode;
    }

    // Content stamp mixed into the characterization key: an EDID change must
    // re-resolve even when the config text is unchanged.
    std::string edidFingerprint(const std::vector<uint8_t>& blob) {
      uint64_t hash = 1469598103934665603ULL;
      for (const uint8_t byte : blob) {
        hash = (hash ^ byte) * 1099511628211ULL;
      }
      return std::to_string(blob.size()) + ":" + std::to_string(hash);
    }

    // Whether the workspace holds a mapped window in layout or client fullscreen, other than `ignored`.
    bool holdsFullscreenView(const Workspace* workspace, const View* ignored = nullptr) {
      return workspace != nullptr && std::ranges::any_of(workspace->allViews(), [ignored](const View* view) {
               return view != ignored && view->mapped() && (view->layoutFullscreen() || view->currentFullscreen());
             });
    }

#ifdef TRACY_ENABLE
    // Tracy keeps a plot's name pointer and reads it while a capture runs, so
    // the per-output names live for the rest of the process.
    const char* tracyPlotName(std::string name) {
      static std::set<std::string> names;
      return names.insert(std::move(name)).first->c_str();
    }
#endif

  } // namespace

  OutputIdentity Output::identity() const {
    const auto text = [](const char* value) { return value != nullptr ? std::string_view(value) : std::string_view(); };
    return m_output != nullptr
        ? OutputIdentity{
              .connector = text(m_output->name),
              .make = text(m_output->make),
              .model = text(m_output->model),
              .serial = text(m_output->serial),
          }
        : OutputIdentity{};
  }

  struct Output::Preview {
    OutputRule proposed;
    OutputRule previous;
    std::optional<int> automaticX;
    std::optional<float> sdrWhite;
    bool configuredScale = false;
    bool dpmsOff = false;
    bool restoring = false;
  };

  const OutputRule* Output::outputRule() const {
    if (m_preview) {
      return m_preview->restoring ? &m_preview->previous : &m_preview->proposed;
    }
    return findOutputRule(config(), identity());
  }

  void Output::stagePreview(const Config& candidate) {
    auto preview = std::make_unique<Preview>();
    auto& previous = preview->previous;
    if (const auto* rule = outputRule()) {
      previous = *rule;
    }
    if (const auto* rule = findOutputRule(candidate, identity())) {
      preview->proposed = *rule;
    } else {
      preview->proposed.enabled = outputCanAutoEnable(m_output);
    }
    if (previous.transform && !preview->proposed.transform) {
      preview->proposed.transform = WL_OUTPUT_TRANSFORM_NORMAL;
    }

    // Output management may have changed the live desktop since the last reload (output/preview).
    previous.enabled = desktopEnabled();
    previous.scale = m_output->scale;
    previous.transform = m_output->transform;
    if (m_output->width > 0 && m_output->height > 0) {
      previous.mode = OutputMode{m_output->width, m_output->height, m_output->refresh};
    }
    previous.position.reset();
    if (const auto* lo = wlr_output_layout_get(m_server->outputLayout(), m_output)) {
      if (lo->auto_configured) {
        preview->automaticX = lo->x;
      } else {
        previous.position = {lo->x, lo->y};
      }
    }
    preview->configuredScale = m_appliedConfiguredScale;
    preview->sdrWhite = m_runtimeSdrWhite;
    preview->dpmsOff = m_dpmsOff;
    m_preview = std::move(preview);
  }

  void Output::stageRollback() { m_preview->restoring = true; }

  void Output::finishPreview() {
    if (m_preview->restoring) {
      m_appliedConfiguredScale = m_preview->configuredScale;
    }
    m_preview.reset();
  }

  Output::Output(Server& server, wlr_output* output)
      : m_server(&server), m_output(output), m_defaultScale(output->scale),
        m_hdrStaticMetadata(hdrStaticMetadataForOutput(output)), m_scanoutSurface(output) {
    m_output->data = this;
    initRender();
    // Create the scene output before the initial configuration so startup and
    // resume modesets carry rendered content instead of wlroots' empty buffer.
    m_sceneOutput = wlr_scene_output_create(m_server->scene(), m_output);
    if (m_sceneOutput == nullptr) {
      kLog.error("output '{}': failed to create scene output", m_output->name);
      std::abort();
    }
    wlr_scene_output_set_direct_scanout_enabled(m_sceneOutput, configuredDirectScanoutEnabled());
    // Before the first commit: effectCapturePending() reads it.
    m_zoom = std::make_unique<OutputZoom>(*this);
    m_server->registerAnimatable(m_zoom.get());

    m_frame.notify = onFrame;
    wl_signal_add(&m_output->events.frame, &m_frame);

    m_requestState.notify = onRequestState;
    wl_signal_add(&m_output->events.request_state, &m_requestState);

    m_present.notify = onPresent;
    wl_signal_add(&m_output->events.present, &m_present);

    m_destroy.notify = onDestroy;
    wl_signal_add(&m_output->events.destroy, &m_destroy);

    m_frameRetryTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onFrameRetryTimer, this);
    m_recoveryRetryTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onRecoveryRetryTimer, this);
    m_directScanoutTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onDirectScanoutTimer, this);

    m_startupFrame = server.m_handoff.startupFrame(&server.scene()->tree, output->name);
    if (m_startupFrame.node) {
      wlr_scene_node_place_above(m_startupFrame.node, &server.m_backdrop->node);
      // The greeter keeps its public background for prompt recovery. A desktop may never start a wallpaper client.
      if (!server.loginSession()) {
        constexpr int kStartupFrameTimeoutMs = 5000;
        m_startupFrameTimer =
            wl_event_loop_add_timer(wl_display_get_event_loop(server.display()), onStartupFrameTimeout, this);
        if (!m_startupFrameTimer || wl_event_source_timer_update(m_startupFrameTimer, kStartupFrameTimeoutMs) < 0) {
          clearStartupFrame();
        }
      }
    }
    applyCursorConfig();
    m_desktopEnabled = m_server->initialOutputEnabled(*this);
    if (m_desktopEnabled && server.m_greeterLayout) {
      const auto head = matchGreeterHead(*server.m_greeterLayout, identity(), output);
      m_pendingGreeterFrame = head && head->deferFirstFrame(*output, configuredPosition());
    }
    if (!m_pendingGreeterFrame && !applyConfiguredState()) {
      // Do not advertise a logical output whose initial backend enable failed.
      // Keeping it disabled lets a later output-enable action retry the commit.
      m_desktopEnabled = false;
    }
    updateSceneSdrWhite();
    if (desktopEnabled()) {
      wlr_output_layout_output* layoutOutput = addToLayout();
      wlr_scene_output_layout_add_output(m_server->sceneLayout(), layoutOutput, m_sceneOutput);
    }
    m_server->resolveOutputEffect(*this);
    applyOutputEffects();

    for (uint32_t layer = 0; layer < kLayerCount; ++layer) {
      m_layerTrees[layer] = wlr_scene_tree_create(m_server->sceneRoots().shellLayer(layer));
      m_layerPopupTrees[layer] = wlr_scene_tree_create(m_server->sceneRoots().shellLayer(layer));
    }
    m_backgroundUpdate.notify = onBackgroundUpdate;
    if (!wlr_scene_node_add_update_listener(
            &layerTree(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND)->node, &m_backgroundUpdate
        )) {
      kLog.error("output '{}': failed to watch background scene updates", m_output->name);
      std::abort();
    }
    m_backgroundPopupUpdate.notify = onBackgroundPopupUpdate;
    if (!wlr_scene_node_add_update_listener(
            &layerPopupTree(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND)->node, &m_backgroundPopupUpdate
        )) {
      kLog.error("output '{}': failed to watch background popup updates", m_output->name);
      std::abort();
    }
    m_viewRoot = wlr_scene_tree_create(m_server->sceneRoots().tree(SceneRoot::Windows));
    m_fullscreenRoot = wlr_scene_tree_create(m_server->sceneRoots().tree(SceneRoot::Fullscreen));
    m_pinnedRoot = wlr_scene_tree_create(m_server->sceneRoots().tree(SceneRoot::Pinned));
    arrangeLayers();
    m_workspaceGroup = std::make_unique<WorkspaceGroup>(*m_server, *this);
  }

  bool Output::configuredEnabled() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr ? rule->enabled : outputCanAutoEnable(m_output);
  }

  void Output::scheduleEffectFrame() {
    if (m_handlingFrame) {
      return; // handleFrame arms the next effect frame after its tick
    }
    m_effectFrameDue = true;
    wlr_output_schedule_frame(m_output);
  }

  void Output::scheduleAudioFrame() {
    if (m_server->sessionLocked() || !outputFrameAllowed(m_server->stopping(), m_server->session())) {
      m_effectAudio = {};
      wlr_scene_output_set_effect_audio(m_sceneOutput, m_effectAudio.data());
      return;
    }
    if (!wlr_scene_output_audio_active(m_sceneOutput)) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    armEffectFrame(static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000);
  }

  bool Output::audioPending() const {
    return m_effectAudio != m_server->effects().audio() && wlr_scene_output_audio_active(m_sceneOutput);
  }

  bool Output::liveUniformsPending() const {
    if (!m_output->enabled || m_server->sessionLocked()) {
      return false;
    }
    EffectRegistry& registry = m_server->effects();
    const LiveEffectUniforms* live = registry.liveUniforms(*this);
    if (live == nullptr) {
      return m_effectLiveUniforms.has_value();
    }
    const auto* screen = registry.ledger().suspended()
        ? nullptr
        : registry.preset(m_screenEffectSlot.effectiveName(), EffectKind::Screen);
    return screenLiveUniforms(live, screen) != m_effectLiveUniforms;
  }

  void Output::scheduleLiveUniformsFrame() {
    if (!outputFrameAllowed(m_server->stopping(), m_server->session()) || !liveUniformsPending()) {
      return;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    armEffectFrame(static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000);
  }

  void Output::applyOutputEffects() {
    EffectRegistry& registry = m_server->effects();
    const Effects& settings = config().effects;
    // Nothing configured: touch nothing (no addon, no scene calls). The registry's counts are zero too; a bound
    // screen or cursor slot keeps a ledger instance, so it is still detached below.
    if (settings.presets.empty() && !registry.active() && !registry.persistentReferenced()) {
      m_effectLiveUniforms.reset();
      return;
    }
    wlr_scene_output_set_effect_capture_policy(m_sceneOutput, settings.inCapture);
    const std::string_view screenName = m_screenEffectSlot.effectiveName();
    const std::string_view cursorName = m_server->cursorEffectSlot().effectiveName();
    const bool suspended = registry.ledger().suspended();
    fx_effect_shader* screen = suspended ? nullptr : registry.preset(screenName, EffectKind::Screen);
    const EffectPreset* screenPreset = screen != nullptr ? registry.presetConfig(screenName) : nullptr;
    fx_effect_shader* cursor = suspended ? nullptr : registry.preset(cursorName, EffectKind::Cursor);
    const EffectPreset* cursorPreset = cursor != nullptr ? registry.presetConfig(cursorName) : nullptr;
    bool advancing = true;
#ifdef UMBRIEL_HARNESS
    advancing = !m_server->animationClockFrozen();
#endif
    wlr_scene_output_set_effect_time(m_sceneOutput, m_server->animationClockMsec());
    m_outputEffectsTimed = false;
    m_effectLiveUniforms = screenLiveUniforms(m_output->enabled ? registry.liveUniforms(*this) : nullptr, screen);
    // Register demand after the cursor program and motion history have been updated.
    const auto bind = [&](const void* owner, fx_effect_shader* shader, bool visible) {
      const bool motion = fx_effect_shader_reads(shader, "umbriel_pointer_history")
          || fx_effect_shader_reads(shader, "umbriel_pointer_path");
      const bool readsTime = fx_effect_shader_reads(shader, "umbriel_time")
          || (motion && wlr_scene_output_cursor_motion_active(m_sceneOutput));
      m_outputEffectsTimed = m_outputEffectsTimed || (readsTime && visible);
      registry.updateInstance(
          owner, {.output = this, .visible = visible, .readsTime = readsTime, .advancing = advancing}
      );
    };
    if (screenPreset != nullptr) {
      fx_animation_parameters parameters{};
      registry.fillTimeUniforms(parameters, m_effectSeconds, *screenPreset, screen);
      // The last complete producer snapshot is read at frame time. The shader
      // decides what each numeric input means; nothing here is device-specific.
      if (fx_effect_shader_reads(screen, "umbriel_live_available")) {
        if (fx_uniform* available =
                fx_parameters_add_uniform(&parameters, "umbriel_live_available", FX_UNIFORM_FLOAT, 1)) {
          available->floats[0] = m_effectLiveUniforms.has_value() ? 1.0F : 0.0F;
        }
      }
      if (m_effectLiveUniforms) {
        for (size_t i = 0; i < m_effectLiveUniforms->count && parameters.uniform_count < FX_UNIFORMS_MAX; ++i) {
          const fx_uniform& external = m_effectLiveUniforms->uniforms[i];
          if (fx_uniform* uniform = fx_parameters_add_uniform(&parameters, external.name, external.type, 1)) {
            *uniform = external;
          }
        }
      }
      bind(this, screen, m_output->enabled);
      wlr_scene_output_set_screen_effect(m_sceneOutput, screen, &parameters);
    } else {
      wlr_scene_output_set_screen_effect(m_sceneOutput, nullptr, nullptr);
      registry.removeInstance(this);
    }
    const Cursor* pointer = m_server->cursor();
    if (cursorPreset != nullptr && pointer != nullptr) {
      const double lx = pointer->wlr()->x;
      const double ly = pointer->wlr()->y;
      const bool here = wlr_output_layout_output_at(m_server->outputLayout(), lx, ly) == m_output;
      fx_animation_parameters parameters{};
      registry.fillTimeUniforms(parameters, m_effectSeconds, *cursorPreset, cursor);
      wlr_scene_output_set_cursor_effect(m_sceneOutput, cursor, &parameters, cursorPreset->radius);
      // A newly set cursor program draws nothing until the pointer is pushed after it.
      wlr_scene_output_set_effect_time(m_sceneOutput, m_server->animationClockMsec());
      wlr_scene_output_set_effect_pointer(m_sceneOutput, lx, ly, pointer->visible());
      bind(&m_cursorEffectOwner, cursor, m_output->enabled && here && pointer->visible());
    } else {
      wlr_scene_output_set_cursor_effect(m_sceneOutput, nullptr, nullptr, 0);
      registry.removeInstance(&m_cursorEffectOwner);
    }
  }

  void Output::scheduleEffectCaptureRelease() {
    if (m_effectCaptureBuilt && outputFrameAllowed(m_server->stopping(), m_server->session())) {
      wlr_output_schedule_frame(m_output);
    }
  }

  int Output::externalRenderLocks() const { return m_output->attach_render_locks - (m_animationRenderLocked ? 1 : 0); }

  bool Output::effectCapturePending(int captureLocks) const {
    // Keyed on configuration, not instances: a close snapshot keeps its window slots after its instances leave.
    return captureLocks > 0
        && !config().effects.inCapture
        && (m_server->effects().inPlaceReferenced() || m_zoom->zoomed());
  }

  bool Output::captureExclusionPending(int captureLocks) const {
    return captureLocks > 0 && umbrielfx_scene_has_capture_exclusion(m_sceneOutput->scene);
  }

  unsigned Output::effectEligible() const { return m_server->effects().ledger().eligible(this); }

  wlr_box Output::layoutBox() const {
    wlr_box box{.x = m_arrangedLayoutX, .y = m_arrangedLayoutY, .width = 0, .height = 0};
    wlr_output_effective_resolution(m_output, &box.width, &box.height);
    if (const wlr_output_layout_output* layoutOutput = wlr_output_layout_get(m_server->outputLayout(), m_output)) {
      box.x = layoutOutput->x;
      box.y = layoutOutput->y;
    }
    return box;
  }

  wlr_box Output::usableArea() const {
    wlr_box area = m_localUsableArea;
    const wlr_box box = layoutBox();
    area.x += box.x;
    area.y += box.y;
    return area;
  }

  HdrMode Output::hdrMode() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr ? rule->hdr : HdrMode::Off;
  }

  bool Output::hdrRequested() const {
    if (wlr_surface* surface = m_server->seat()->wlr()->keyboard_state.focused_surface) {
      if (View* view = View::fromSurface(surface); view != nullptr && view->mapped() && view->currentOutput() == this) {
        if (const std::optional<HdrMode> mode = view->resolvedRules().hdr) {
          const bool fullscreen = view->layoutFullscreen() || view->currentFullscreen();
          return hdrEnabled(*mode, fullscreen, autoHdrEligible(view));
        }
      }
    }
    const HdrMode mode = hdrMode();
    return hdrEnabled(mode, m_fullscreenHdrRequested, m_autoHdrOwner != nullptr);
  }

  bool Output::hdrActive() const { return m_output->image_description != nullptr; }

  bool Output::automaticHdrAvailable() const {
    if (!m_output->enabled || !m_desktopEnabled || !m_hdrAvailable) {
      return false;
    }
    HdrMode mode = hdrMode();
    if (wlr_surface* surface = m_server->seat()->wlr()->keyboard_state.focused_surface) {
      if (View* view = View::fromSurface(surface); view != nullptr && view->mapped() && view->currentOutput() == this) {
        mode = view->resolvedRules().hdr.value_or(mode);
      }
    }
    return mode == HdrMode::Auto;
  }

  void Output::updateHdrAvailability(bool activationRejected) {
    m_hdrAvailable = false;
    if (!m_output->enabled
        || !m_desktopEnabled
        || (m_output->supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) == 0
        || (m_output->supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) == 0
        || !m_server->renderer()->features.output_color_transform) {
      return;
    }
    if (hdrActive()) {
      m_hdrAvailable = true;
      return;
    }
    // A successful SDR fallback after a rejected HDR request is not evidence
    // that HDR became available. A later configuration retry can probe again.
    if (activationRejected) {
      return;
    }
    const wlr_drm_format_set* formats = wlr_output_get_primary_formats(m_output, m_server->allocator()->buffer_caps);
    wlr_output_state state{};
    wlr_output_state_init(&state);
    state.allow_reconfiguration = true;
    wlr_output_state_set_color_transform(&state, nullptr);
    const auto description = makeHdrOutputDescription(m_output->default_primaries, m_hdrStaticMetadata);
    if (wlr_output_state_set_image_description(&state, &description)) {
      m_hdrAvailable = selectHdrRenderFormat(m_output->render_format, [&](uint32_t format) {
                         if (formats != nullptr && wlr_drm_format_set_get(formats, format) == nullptr) {
                           return false;
                         }
                         wlr_output_state_set_render_format(&state, format);
                         if (wlr_output_test_state(m_output, &state)) {
                           return true;
                         }
                         // The real activation path can drop VRR when HDR needs it disabled.
                         if (m_output->adaptive_sync_supported
                             && m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED) {
                           wlr_output_state_set_adaptive_sync_enabled(&state, false);
                           return wlr_output_test_state(m_output, &state);
                         }
                         return false;
                       }).has_value();
    }
    wlr_output_state_finish(&state);
    if (m_hdrAvailable && hdrRequested()) {
      // A mode change can make a previously rejected request usable. Retry at
      // the frame boundary instead of treating its old SDR fallback as final.
      m_hdrTransition.recordCommit(true, false, true);
      scheduleFullFrame();
    }
  }

  bool Output::bitDepthActive() const {
    return deriveTenBitSdrActive(m_output->enabled, hdrActive(), m_output->render_format);
  }

  float Output::configuredSdrWhite() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr ? rule->sdrWhite : 203.0F;
  }

  float Output::sdrWhite() const { return m_runtimeSdrWhite.value_or(configuredSdrWhite()); }

  SdrTransfer Output::configuredSdrTransfer() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr ? rule->sdrTransfer : SdrTransfer::Gamma22;
  }

  SdrGamut Output::configuredSdrGamut() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr ? rule->sdrGamut : SdrGamut::Native;
  }

  std::string Output::configuredColorProfile() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr ? rule->colorProfile : "none";
  }

  wlr_color_transform* Output::stagedSdrGamutTransform() const {
    return sdrGamutStaged(m_sdrGamutTransform != nullptr, configuredSdrGamut(), hdrActive()) ? m_sdrGamutTransform.get()
                                                                                             : nullptr;
  }

  // Resolves the panel characterization (ICC file, EDID, or none) and builds
  // the SDR gamut transform from it; the description refresh fires on every
  // path that leaves the resolved state changed.
  void Output::updateSdrGamutTransform(const OutputRule* rule, bool force) {
    const std::string source = rule != nullptr ? rule->colorProfile : "none";
    const SdrGamut gamut = rule != nullptr ? rule->sdrGamut : SdrGamut::Native;
    // The key carries the profile file's mtime and the EDID fingerprint, so an
    // edited profile or a changed EDID re-reads on re-apply without waiting for
    // anything else to change.
    std::string key = source
        + "|"
        + std::to_string(rule != nullptr ? rule->colorProfileMtime : 0LL)
        + "|"
        + (gamut == SdrGamut::Srgb ? "srgb" : "native");
    if (source != "none") {
      key += "|" + edidFingerprint(edidBlobForOutput(m_output));
    }
    if (!force && m_sdrGamutResolved && m_sdrGamutSource == key) {
      return;
    }
    m_sdrGamutSource = key;
    m_sdrGamutResolved = true;
    m_sdrGamutTransform.reset();
    m_sdrCalibration = false;
    m_panelDecodeTransform.reset();
    m_panelColorimetry.reset();
    m_iccProfile.reset();
    m_resolvedColorProfile = "none";

    // A changed characterization changes protocol output descriptions (the
    // panel's custom primaries), so the description refresh must re-fire here.
    if (source == "none") {
      m_server->updateColorPreferences();
      return;
    }

    // Characterization priority: ICC file > EDID > none. Failures fall back
    // down that chain instead of failing the config (never fail the output).
    std::optional<PanelColorimetry> panel;
    ColorTransformPtr calibration;
    const auto stageTransform = [this](ColorTransformPtr encode, wlr_color_transform* ramp) {
      if (ramp != nullptr) {
        wlr_color_transform* stages[] = {encode.get(), ramp};
        ColorTransformPtr calibrated(wlr_color_transform_init_pipeline(stages, std::size(stages)));
        if (calibrated) {
          m_sdrCalibration = true;
          encode = std::move(calibrated);
        } else {
          kLog.warn("output '{}': failed to stage the vcgt calibration ramp", m_output->name);
        }
      }
      m_sdrGamutTransform = std::move(encode);
    };
    if (source != "edid") {
      // The apply-time read is authoritative: the load-time check only rejects
      // obviously unusable paths, and the file can have changed or disappeared
      // since. O_NONBLOCK plus the regular-file check keeps a FIFO or device
      // path from blocking the compositor thread.
      constexpr size_t kMaxProfileBytes = 32 * 1024 * 1024;
      const std::string& profilePath = source;
      std::vector<uint8_t> bytes;
      const int fd = open(profilePath.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
      if (fd < 0) {
        kLog.warn("output '{}': cannot read color profile '{}'; falling back to EDID", m_output->name, profilePath);
      } else {
        struct stat metadata{};
        if (fstat(fd, &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
          kLog.warn(
              "output '{}': color profile '{}' must be a readable regular file; falling back to EDID", m_output->name,
              profilePath
          );
        } else if (metadata.st_size <= 0 || static_cast<std::uint64_t>(metadata.st_size) > kMaxProfileBytes) {
          kLog.warn("output '{}': cannot read color profile '{}'; falling back to EDID", m_output->name, profilePath);
        } else {
          bytes.resize(static_cast<size_t>(metadata.st_size));
          size_t filled = 0;
          while (filled < bytes.size()) {
            const ssize_t count = read(fd, bytes.data() + filled, bytes.size() - filled);
            if (count <= 0) {
              bytes.clear();
              break;
            }
            filled += static_cast<size_t>(count);
          }
          if (bytes.empty()) {
            kLog.warn("output '{}': cannot read color profile '{}'; falling back to EDID", m_output->name, profilePath);
          }
        }
        close(fd);
      }
      if (!bytes.empty()) {
        IccParse parsed = parseIccProfile(bytes);
        for (const std::string& warning : parsed.warnings) {
          kLog.warn("output '{}': color profile '{}': {}", m_output->name, profilePath, warning);
        }
        if (parsed.hasDisplayLuts) {
          if (gamut == SdrGamut::Srgb && m_server->renderer()->features.output_color_transform) {
            ColorTransformPtr encode(wlr_color_transform_init_linear_to_icc(bytes.data(), bytes.size()));
            SharedColorTransform decode =
                shareColorTransform(fx_color_transform_init_icc_to_linear(bytes.data(), bytes.size()));
            if (encode && decode) {
              stageTransform(std::move(encode), parsed.calibration.get());
              m_panelDecodeTransform = std::move(decode);
              m_resolvedColorProfile = profilePath;
              m_iccProfile = iccStoreForFileProfile(bytes);
              kLog.info("output '{}': SDR gamut mapping active ({} through a 3D ICC LUT)", m_output->name, source);
              m_server->updateColorPreferences();
              return;
            }
            parsed.error = "failed to build output ICC transforms";
          } else {
            parsed.error = "3D ICC LUTs need sdr_gamut = \"srgb\" and an FP16 output renderer";
          }
        }
        if (parsed.colorimetry) {
          panel = std::move(parsed.colorimetry);
          calibration = std::move(parsed.calibration);
          m_resolvedColorProfile = profilePath;
          // The advertised profile is the file exactly as configured.
          m_iccProfile = iccStoreForFileProfile(bytes);
        } else {
          kLog.warn(
              "output '{}': color profile '{}' rejected ({}); falling back to EDID", m_output->name, profilePath,
              parsed.error
          );
        }
      }
    }
    if (!panel) {
      panel = panelColorimetryFromEdid(edidBlobForOutput(m_output), m_output->default_primaries);
      if (!panel) {
        kLog.warn(
            "output '{}': no usable color characterization ({}); SDR gamut mapping stays inactive", m_output->name,
            source == "edid" ? "no EDID" : "no EDID fallback"
        );
        m_server->updateColorPreferences();
        return;
      }
      // EDID characterization: the advertised profile is synthesized from the
      // panel colorimetry (nothing when built without lcms2).
      m_resolvedColorProfile = "edid";
      m_iccProfile = iccStoreForPanel(&*panel);
    }
    m_panelColorimetry = std::move(panel);

    // "native" stages no SDR output transform at all: pixels stay bit-identical
    // to an uncharacterized output even with a profile configured. The protocol
    // descriptions follow the same rule: they name the sRGB destination the
    // renderer writes, so a client that tags with them renders identically too
    // (see ColorManager::descriptionForOutput).
    if (gamut == SdrGamut::Native) {
      m_server->updateColorPreferences();
      return;
    }
    if (!m_server->renderer()->features.output_color_transform) {
      kLog.warn("output '{}': SDR gamut mapping needs the renderer's FP16 output transform", m_output->name);
      m_server->updateColorPreferences();
      return;
    }

    ColorTransformPtr transform(buildSdrGamutTransform(*m_panelColorimetry));
    if (transform == nullptr) {
      kLog.error("output '{}': failed to build the SDR gamut transform", m_output->name);
      m_server->updateColorPreferences();
      return;
    }
    // A sampled curve has no named or power form on the content path, so the
    // advertised description carries a decode table. Refuse to stage the
    // mapping without it: content tagged with the advertised description would
    // otherwise decode through the wrong curve.
    if (m_panelColorimetry->transfer.kind == PanelTransfer::Kind::Curve
        && m_panelColorimetry->transfer.exponent <= 0.0F) {
      m_panelDecodeTransform = shareColorTransform(buildPanelDecodeTransform(*m_panelColorimetry));
      if (m_panelDecodeTransform == nullptr) {
        kLog.error("output '{}': failed to build the SDR panel decode table", m_output->name);
        m_server->updateColorPreferences();
        return;
      }
    }
    stageTransform(std::move(transform), calibration.get());
    kLog.info("output '{}': SDR gamut mapping active ({} into panel colorimetry)", m_output->name, source);
    m_server->updateColorPreferences();
  }

  void Output::setRuntimeSdrWhite(float nits) {
    if (m_runtimeSdrWhite && *m_runtimeSdrWhite == nits) {
      return;
    }
    m_runtimeSdrWhite = nits;
    kLog.info("output '{}': live SDR white {} cd/m2", m_output->name, nits);
    updateSceneSdrWhite();
    markBlurBackgroundDirty();
    m_server->updateColorPreferences();
    wlr_output_schedule_frame(m_output);
  }

  int Output::configuredBitDepth() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr ? rule->bitDepth : 8;
  }

  bool Output::configuredDirectScanoutEnabled() const {
    const OutputRule* rule = outputRule();
    return rule == nullptr || rule->directScanout;
  }

  bool Output::configuredTearingAllowed() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr && rule->allowTearing;
  }

  bool Output::configuredCyclicWorkspaces() const {
    const OutputRule* rule = outputRule();
    return rule != nullptr && rule->cyclicWorkspaces;
  }

  View* Output::tearingCandidate() const {
    const Workspace* workspace = m_workspaceGroup != nullptr ? m_workspaceGroup->active() : nullptr;
    if (workspace == nullptr) {
      return nullptr;
    }
    const auto eligible = [this](View* view) {
      return view != nullptr
          && view->mapped()
          && view->onActiveWorkspace()
          && view->currentOutput() == this
          && view->layoutFullscreen()
          && view->currentFullscreen();
    };
    if (View* focused = workspace->focusedView(); eligible(focused)) {
      return focused;
    }
    const auto& views = workspace->allViews();
    const auto candidate = std::ranges::find_if(views, eligible);
    return candidate != views.end() ? *candidate : nullptr;
  }

  bool Output::tearingEligible(View* view) const {
    if (view == nullptr || tearingCandidate() != view) {
      return false;
    }
    return tearingEnabled(
        configuredTearingAllowed(), view->resolvedRules().allowTearing,
        m_server->surfaceTreeTearingAsync(view->rootSurface())
    );
  }

  bool Output::tearingRequested() const { return tearingEligible(tearingCandidate()); }

  std::optional<bool> Output::lastPresentationVsync() const {
    if (!m_lastPresentationFlags || *m_lastPresentationFlags == 0) {
      return std::nullopt;
    }
    return (*m_lastPresentationFlags & WLR_OUTPUT_PRESENT_VSYNC) != 0;
  }

  void Output::resetTearingState() {
    m_tearingFallbackReason.clear();
    m_tearingRecovery.reset();
    wlr_output_schedule_frame(m_output);
  }

  void Output::applyDirectScanoutConfig() {
    wlr_scene_output_set_direct_scanout_enabled(m_sceneOutput, configuredDirectScanoutEnabled());
  }

  void Output::setHdrFallbackReason(std::string_view reason) {
    if (m_hdrFallbackReason == reason) {
      return;
    }
    m_hdrFallbackReason = reason;
    if (!reason.empty()) {
      kLog.warn("output '{}': HDR unavailable: {}", m_output->name, reason);
    }
  }

  void Output::setBitDepthFallbackReason(std::string_view reason) {
    if (m_bitDepthFallbackReason == reason) {
      return;
    }
    m_bitDepthFallbackReason = reason;
    if (!reason.empty()) {
      kLog.warn("output '{}': 10-bit SDR unavailable: {}", m_output->name, reason);
    }
  }

  void Output::updateSceneSdrWhite() {
    if (m_sceneOutput == nullptr) {
      return;
    }
    const float level = hdrActive() ? sdrWhite() : 0.0F;
    wlr_scene_output_set_sdr_white_level(m_sceneOutput, level);
    updateSceneHdrWhitePoint(wlr_gamma_control_manager_v1_get_control(m_server->gammaManager(), m_output));
  }

  void Output::updateSceneHdrWhitePoint(wlr_gamma_control_v1* control) {
    if (m_sceneOutput == nullptr) {
      return;
    }
    const auto white = hdrWhitePointFromGamma(
        control != nullptr ? control->table : nullptr, control != nullptr ? control->ramp_size : 0
    );
    wlr_scene_output_set_hdr_white_point(m_sceneOutput, white.data());
  }

  void Output::finishGreeterLayout(bool applied) {
    if (m_pendingGreeterFrame && !applied && !applyOutputState()) {
      kLog.warn("output '{}': could not apply automatic login mode", m_output->name);
    }
    if (m_pendingGreeterFrame && desktopEnabled()) {
      wlr_output_schedule_frame(m_output);
    }
    m_pendingGreeterFrame = false;
    placeStartupFrame();
  }

  int Output::onStartupFrameTimeout(void* data) {
    static_cast<Output*>(data)->clearStartupFrame();
    return 0;
  }

  void Output::clearStartupFrame() {
    if (m_startupFrameTimer) {
      wl_event_source_remove(m_startupFrameTimer);
      m_startupFrameTimer = nullptr;
    }
    if (m_startupFrame.node) {
      wlr_scene_node_destroy(m_startupFrame.node);
      m_startupFrame = {};
    }
  }

  void Output::placeStartupFrame(const wlr_output_state* pending) const {
    if (m_startupFrame.node) {
      m_startupFrame.place(pending ? pendingSceneBox(*m_output, *pending, *m_sceneOutput) : layoutBox());
    }
  }

  void Output::FrameMaskDeleter::operator()(wlr_scene_rect* mask) const {
    if (wallpaper) {
      wlr_scene_node_place_above(wallpaper, backdrop);
    }
    wlr_scene_node_destroy(&mask->node);
  }

  Output::FrameMask Output::createConfiguredFrameMask(const wlr_output_state& state) const {
    const wlr_box box = pendingSceneBox(*m_output, state, *m_sceneOutput);
    if (box.width <= 0 || box.height <= 0) {
      kLog.error("output '{}': configured frame has no secure logical extent", m_output->name);
      return nullptr;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect* mask = wlr_scene_rect_create(&m_server->scene()->tree, box.width, box.height, color.data());
    if (mask == nullptr) {
      kLog.error("output '{}': failed to create secure mask for configured frame", m_output->name);
      return nullptr;
    }
    wlr_scene_node_set_position(&mask->node, box.x, box.y);
    wlr_scene_node_raise_to_top(&mask->node);
    // Only the private login compositor may show the public image over a locked output.
    auto* wallpaper = m_startupFrame.node;
    if (wallpaper
        && wallpaper->parent == mask->node.parent
        && (!m_server->sessionLocked() || m_server->loginSession())) {
      m_startupFrame.place(box);
      wlr_scene_node_place_above(wallpaper, &mask->node);
      return FrameMask(mask, FrameMaskDeleter{wallpaper, &m_server->m_backdrop->node});
    }
    return FrameMask(mask);
  }

  bool Output::applyConfiguredState(bool stageGeometry, bool forceModeset) {
    if (m_server->stopping()) {
      return false;
    }
    if (m_workspaceGroup != nullptr) {
      m_workspaceGroup->abandonReveal();
    }
    const OutputRule* rule = outputRule();
    // Never force from the routine re-apply path: the key below carries the
    // profile's mtime and the EDID fingerprint, so only real changes may
    // re-read and rebuild. Force stays reserved for the mode-change path.
    updateSdrGamutTransform(rule, false);
    const auto sdrTransfer = configuredSdrTransfer() == SdrTransfer::Srgb ? WLR_COLOR_TRANSFER_FUNCTION_SRGB
                                                                          : WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
    if (!wlr_scene_output_set_sdr_transfer_function(m_sceneOutput, sdrTransfer)) {
      kLog.error("output '{}': failed to apply SDR transfer function", m_output->name);
      return false;
    }
    const std::optional<double> configuredScale = rule != nullptr ? rule->scale : std::nullopt;
    const bool enabled = desktopEnabled() && !m_dpmsOff;
    wlr_output_state state{};
    wlr_output_state_init(&state);
    if (stageGeometry && (forceModeset || outputEnableNeedsStaging(*m_output, enabled))) {
      wlr_output_state_set_enabled(&state, enabled);
    }

    const bool hdrWasActive =
        hdrActive() || m_server->connectorHdrState().mayHoldHdr(m_output->backend, m_output->name);
    const bool hdrRequested = this->hdrRequested();

    // Stage geometry.
    bool scaleStaged = false;
    ConfiguredModeChoice choice;
    wlr_output_mode* stagedMode = nullptr;
    wlr_output_mode* keptLiveMode = nullptr;
    if (enabled && stageGeometry) {
      if (rule != nullptr && rule->mode && wlr_output_is_wl(m_output)) {
        kLog.info("output '{}': mode is ignored in nested sessions", m_output->name);
      }
      choice = chooseConfiguredMode(m_output, rule, m_server->loginSession());
      stagedMode = choice.spec ? choice.mode : nullptr;
      if (choice.mode != nullptr) {
        if (forceModeset) {
          wlr_output_state_set_mode(&state, choice.mode);
        } else {
          keptLiveMode = keepLiveModeOrStage(state, *m_output, choice.mode);
        }
      } else if (choice.custom) {
        wlr_output_state_set_custom_mode(&state, choice.spec->width, choice.spec->height, choice.spec->refreshMHz);
      }

      if (configuredScale) {
        wlr_output_state_set_scale(&state, static_cast<float>(*configuredScale));
        scaleStaged = true;
      } else if (m_appliedConfiguredScale) {
        wlr_output_state_set_scale(&state, m_defaultScale);
        scaleStaged = true;
      }
      if (rule != nullptr && rule->transform) {
        wlr_output_state_set_transform(&state, static_cast<wl_output_transform>(*rule->transform));
      }
    }

    // A preview or rollback must finish before the IPC reply releases the snapshot.
    if (m_preview && stageGeometry) {
      state.allow_reconfiguration = true;
    }
    if (enabled && (!stageGeometry || forceModeset)) {
      // Image-description and max-bpc changes may require a modeset even
      // though the live mode and geometry stay unchanged.
      state.allow_reconfiguration = true;
    }

    // VRR variants. Try with VRR first (if requested and supported), then without.
    const bool vrrRequested = enabled && configuredVrrEnabled();
    const bool vrrSupported = m_output->adaptive_sync_supported;
    if (vrrRequested && !vrrSupported) {
      kLog.warn("output '{}': VRR requested but adaptive sync is not supported", m_output->name);
    }

    const bool vrrLive = m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    // A new mode, configuration, or HDR state may let a frame commit switch VRR where it was rejected before.
    m_vrrTransition.reset();
    // An HDR transition modesets, so it could switch VRR on where a frame commit cannot; if the driver then rejects
    // switching it off again, VRR stays on after the fullscreen content that wanted it is gone. Leave enabling to the
    // frame path, which tests the change and remembers a rejection.
    const bool tryVrrOn = vrrRequested && vrrSupported && (stageGeometry || vrrLive);

    // HDR pre-flight.
    std::string_view earlyHdrFail;
    bool imageDescAvailable = false;
    wlr_output_image_description hdrDescription{};
    if (enabled && hdrRequested) {
      if ((m_output->supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) == 0) {
        earlyHdrFail = "display does not advertise PQ";
      } else if ((m_output->supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) == 0) {
        earlyHdrFail = "display does not advertise BT.2020 primaries";
      } else if (!m_server->renderer()->features.output_color_transform) {
        earlyHdrFail = "renderer lacks FP16 output transform";
      } else {
        hdrDescription = makeHdrOutputDescription(m_output->default_primaries, m_hdrStaticMetadata);

        if (!wlr_output_state_set_image_description(&state, &hdrDescription)) {
          earlyHdrFail = "failed to stage HDR image description";
        } else {
          imageDescAvailable = true;
        }
      }
    }

    const wlr_drm_format_set* primaryFormats =
        enabled ? wlr_output_get_primary_formats(m_output, m_server->allocator()->buffer_caps) : nullptr;
    const int bitDepth = configuredBitDepth();

    const auto tenBitFormatName = [](uint32_t fmt) { return fmt == DRM_FORMAT_XRGB2101010 ? "XR30" : "XB30"; };

    const auto isPrimaryFormat = [&](uint32_t fmt) {
      return primaryFormats == nullptr || wlr_drm_format_set_get(primaryFormats, fmt) != nullptr;
    };
    const auto stageVrr = [&](bool vrr) {
      if (vrrSupported) {
        wlr_output_state_set_adaptive_sync_enabled(&state, vrr);
      }
    };
    const GammaTransitionOps gammaOps{
        .clear = [&] { wlr_output_state_set_color_transform(&state, nullptr); },
        .apply =
            [&] {
              wlr_gamma_control_v1* control =
                  wlr_gamma_control_manager_v1_get_control(m_server->gammaManager(), m_output);
              if (wlr_gamma_control_v1_apply(control, &state)) {
                return true;
              }
              if (control != nullptr) {
                wlr_gamma_control_v1_send_failed_and_destroy(control);
              }
              return false;
            },
    };

    // wlroots writes max bpc only in commits that allow a modeset, and the kernel may require one to change
    // colorspace or to switch HDR on or off.
    const auto allowModesetForColorChange = [&](uint32_t fmt, bool hdr) {
      if (colorChangeNeedsModeset(*m_output, fmt, hdr)) {
        state.allow_reconfiguration = true;
      }
    };

    const auto stageHdr = [&](uint32_t fmt, bool vrr) -> bool {
      if (!isPrimaryFormat(fmt)) {
        return false;
      }
      stageVrr(vrr);
      (void)stageGammaForOutputMode(GammaOutputMode::Hdr, gammaOps);
      wlr_output_state_set_image_description(&state, &hdrDescription);
      wlr_output_state_set_render_format(&state, fmt);
      allowModesetForColorChange(fmt, true);
      return true;
    };

    const auto stageSdr = [&](uint32_t fmt, bool vrr) -> bool {
      if (fmt != DRM_FORMAT_XRGB8888 && !isPrimaryFormat(fmt)) {
        return false;
      }
      stageVrr(vrr);
      (void)stageGammaForOutputMode(GammaOutputMode::Sdr, gammaOps);
      wlr_output_state_set_render_format(&state, fmt);
      allowModesetForColorChange(fmt, false);
      return true;
    };

    // Run the format sequence, retrying with the preferred mode on failure.
    bool anyCommitted = false;
    bool usedModeFallback = false;
    std::string_view pendingHdrFail = earlyHdrFail;
    std::string_view pendingSdr10Fail;
    bool hdrRejected = !earlyHdrFail.empty();
    bool deferredForPageFlip = false;

    if (enabled) {
      const FormatSequenceParams seqParams{
          .hdrRequested = hdrRequested,
          .imageDescAvailable = imageDescAvailable,
          .hdrWasActive = hdrWasActive,
          .currentRenderFormat = m_output->render_format,
          .bitDepth = bitDepth,
          .tryVrrOn = tryVrrOn,
          .configuredModeSpec = choice.spec ? &*choice.spec : nullptr,
          .preferredMode = stageGeometry ? preferredFallbackMode(m_output, stagedMode) : nullptr,
          .keptLiveMode = keptLiveMode,
          .modeFallbackAlreadyWarned = m_modeFallbackWarned,
          .vrrDroppedTier = m_vrrDroppedTier,
          .earlyHdrFail = earlyHdrFail,
      };

      const FormatSequenceOps seqOps{
          .stageSdr = stageSdr,
          .stageHdr = stageHdr,
          .test =
              [&] {
                // A kept live mode leaves wlroots nothing to change, so it skips the KMS test unless a buffer is sent.
                if (keptLiveMode != nullptr
                    && !wlr_output_configure_primary_swapchain(m_output, &state, &m_output->swapchain)) {
                  return false;
                }
                return wlr_output_test_state(m_output, &state);
              },
          .commit = [&] { return commitConfiguredFrame(state, stageGeometry, &deferredForPageFlip); },
          .clearImageDescription = [&] { wlr_output_state_set_image_description(&state, nullptr); },
          .stageMode = [&](wlr_output_mode* mode) { wlr_output_state_set_mode(&state, mode); },
          .warnModeFallback =
              [&](std::string_view requested, const wlr_output_mode& fallback) {
                kLog.warn(
                    "output '{}': configured mode {} could not be applied, using preferred mode "
                    "{}x{}@{}mHz",
                    m_output->name, requested, fallback.width, fallback.height, fallback.refresh
                );
              },
          .warnVrrDropped =
              [&](FormatTier tier) {
                switch (tier) {
                case FormatTier::Hdr:
                  kLog.warn("output '{}': HDR is incompatible with VRR, keeping VRR disabled", m_output->name);
                  break;
                case FormatTier::Sdr10:
                  kLog.warn("output '{}': 10-bit SDR is incompatible with VRR, keeping VRR disabled", m_output->name);
                  break;
                case FormatTier::Sdr8:
                  kLog.warn(
                      "output '{}': configured state commit failed with VRR enabled, keeping VRR disabled",
                      m_output->name
                  );
                  break;
                }
              },
      };

      const FormatSequenceResult seq = runFormatSequence(seqParams, seqOps);
      anyCommitted = seq.committed;
      usedModeFallback = seq.usedModeFallback;
      if (seq.usedLiveModeRetry) {
        kLog.info(
            "output '{}': backend rejected keeping live mode {}x{}@{}mHz, retried with a modeset", m_output->name,
            keptLiveMode->width, keptLiveMode->height, keptLiveMode->refresh
        );
      }
      if (seq.modeFallbackWarnedNow) {
        m_modeFallbackWarned = true;
      }
      if (seq.committed) {
        m_vrrDroppedTier = seq.vrrDropped ? std::optional(seq.committedTier) : std::nullopt;
        if (seq.committedTier == FormatTier::Hdr) {
          kLog.info(
              "output '{}': selected HDR render format {}", m_output->name, tenBitFormatName(seq.committedFormat)
          );
        } else if (seq.committedTier == FormatTier::Sdr10) {
          kLog.info(
              "output '{}': selected 10-bit SDR render format {}", m_output->name, tenBitFormatName(seq.committedFormat)
          );
        }
      }
      pendingHdrFail = seq.hdrFail;
      pendingSdr10Fail = seq.sdr10Fail;
      hdrRejected = hdrRequested && !seq.retry && !seq.hdrFail.empty();
    } else {
      anyCommitted = wlr_output_commit_state(m_output, &state);
    }

    const bool imageDescriptionCommitted = (state.committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION) != 0;
    wlr_output_state_finish(&state);
    if (deferredForPageFlip) {
      m_pageFlipRetry.defer(stageGeometry);
      updateSceneSdrWhite();
      markBlurBackgroundDirty();
      m_server->updateColorPreferences();
      kLog.info("output '{}': page flip pending, deferring configured state to the next frame", m_output->name);
      scheduleFullFrame();
      return true;
    }
    m_pageFlipRetry.reset();
    m_hdrTransition.recordCommit(enabled, hdrRequested, anyCommitted);
    if (anyCommitted) {
      m_server->connectorHdrState().recordCommit(
          m_output->backend, m_output->name, imageDescriptionCommitted, hdrActive()
      );
    }
    if (hdrRejected) {
      m_hdrAvailable = false;
    }
    if (!anyCommitted) {
      // A failed candidate may have prepared the scene for the requested
      // transfer function. Keep the renderer aligned with the live output.
      updateSceneSdrWhite();
      markBlurBackgroundDirty();
      m_server->updateColorPreferences();
      kLog.error("output '{}': failed to commit configured state", m_output->name);
      return false;
    }
    if (stageGeometry && m_preview && !m_preview->restoring && usedModeFallback) {
      return false;
    }
    if (stageGeometry && !usedModeFallback) {
      m_modeFallbackWarned = false;
    }
    if (enabled && scaleStaged) {
      m_appliedConfiguredScale = configuredScale.has_value();
    }
    if (enabled) {
      // Every successful enabled-state commit above staged either an HDR bypass
      // or the latest SDR gamma table.
      m_gammaDirty = false;
    }
    const bool hdrIsActive = hdrActive();
    if (hdrIsActive) {
      m_hdrAvailable = true;
      setHdrFallbackReason({});
    } else {
      if (!hdrRequested) {
        setHdrFallbackReason({});
      } else if (enabled) {
        if (!pendingHdrFail.empty()) {
          m_hdrAvailable = false;
        }
        setHdrFallbackReason(pendingHdrFail);
      }
    }
    if (!enabled || bitDepthActive() || hdrIsActive || bitDepth != 10) {
      setBitDepthFallbackReason({});
    } else {
      setBitDepthFallbackReason(pendingSdr10Fail);
    }
    updateSceneSdrWhite();
    m_server->updateIdleInhibit();
    if (!enabled && shouldDeferScratchRetirement()) {
      armScratchRetirementIdle();
    }
    if (enabled) {
      kLog.info(
          "output '{}': applied mode={}x{}@{}mHz scale={} transform={}", m_output->name, m_output->width,
          m_output->height, m_output->refresh, m_output->scale, static_cast<int>(m_output->transform)
      );
    } else if (!desktopEnabled()) {
      const OutputRule* rule = outputRule();
      if (rule == nullptr && !outputCanAutoEnable(m_output)) {
        kLog.info(
            "output '{}': not enabled automatically because it has no preferred mode or display identity",
            m_output->name
        );
      } else {
        kLog.info("output '{}': disabled by {}", m_output->name, configuredEnabled() ? "output management" : "config");
      }
    } else {
      kLog.info("output '{}': powered off", m_output->name);
    }
    if (stageGeometry) {
      updateHdrAvailability(hdrRejected);
    }
    if (vrrRequested && !tryVrrOn) {
      updateVrr();
    }
    m_server->updateColorPreferences();
    return true;
  }

  FormatCommitResult
  Output::commitConfiguredFrame(const wlr_output_state& state, bool stageGeometry, bool* deferredForPageFlip) {
    const bool targetHdr = state.image_description != nullptr;
    wlr_scene_output_set_sdr_white_level(m_sceneOutput, targetHdr ? sdrWhite() : 0.0F);
    wlr_damage_ring_add_whole(&m_sceneOutput->damage_ring);
    // The cache may need a new size, format or SDR curve; re-render it in this frame.
    markBlurBackgroundDirty();

    wlr_output_state frameState{};
    wlr_output_state_init(&frameState);
    if (!wlr_output_state_copy(&frameState, &state)) {
      wlr_output_state_finish(&frameState);
      return FormatCommitResult::Retry;
    }

    FrameMask secureMask;
    const bool unbound = wlr_output_layout_get(m_server->outputLayout(), m_output) == nullptr;
    if (stageGeometry && (m_server->sessionLocked() || unbound)) {
      // An unbound scene output still samples the scene origin, and a
      // locked geometry change can outgrow the permanent blank until the
      // layout callback resizes it. Render this configured frame through
      // a temporary opaque mask so neither path exposes unrelated content.
      secureMask = createConfiguredFrameMask(frameState);
      if (secureMask == nullptr) {
        wlr_output_state_finish(&frameState);
        return FormatCommitResult::Retry;
      }
    }

    const int captureLocks = externalRenderLocks();
    wlr_scene_output_state_options sceneOptions{};
    sceneOptions.defer_scratch_retirement = shouldDeferScratchRetirement();
    sceneOptions.capture_sdr = targetHdr && captureLocks > 0;
    sceneOptions.effect_capture_pending = effectCapturePending(captureLocks);
    sceneOptions.capture_exclusion = captureExclusionPending(captureLocks);
    m_effectCaptureBuilt = sceneOptions.effect_capture_pending || sceneOptions.capture_exclusion;
    // The SDR gamut mapping rides the scene's supplied transform. An active
    // HDR image description owns the output transform instead (the scene
    // asserts the two are never combined).
    if (sdrGamutStaged(m_sdrGamutTransform != nullptr, configuredSdrGamut(), targetHdr)) {
      sceneOptions.color_transform = m_sdrGamutTransform.get();
    }

    const RenderedStateCommitResult commitResult = commitRenderedState(
        frameState,
        [&](wlr_output_state& pending) { return wlr_scene_output_build_state(m_sceneOutput, &pending, &sceneOptions); },
        [&](const wlr_output_state& pending) {
          SceneCommit observation(*this, pending);
          return wlr_output_commit_state(m_output, &pending);
        }
    );
    secureMask.reset();
    const bool commitAttempted =
        commitResult == RenderedStateCommitResult::Committed || commitResult == RenderedStateCommitResult::CommitFailed;
    const bool commitOk = commitResult == RenderedStateCommitResult::Committed;
    if (commitResult == RenderedStateCommitResult::MissingBuffer) {
      kLog.error("output '{}': configured scene state has no buffer", m_output->name);
    }
    const bool recoveringFromFailedCommit = m_tearingRecovery.regularCommitPending();
    if (commitAttempted) {
      m_tearingRecovery.recordCommit(false, commitOk);
    }
    if (commitOk) {
      m_lastCommitTearing = false;
      m_trackingPresentation = true;
      m_trackedPresentationCommitSeq = m_output->commit_seq;
      m_lastPresentationPresented.reset();
      m_lastPresentationFlags.reset();
      if (recoveringFromFailedCommit && !m_tearingRecovery.regularCommitPending()) {
        m_tearingFallbackReason = "recovered with regular page flip";
      }
      if (SessionLock* lock = m_server->sessionLock()) {
        lock->handleOutputCommit(*this, m_output->commit_seq);
      }
    }
    const bool modesetAllowed = frameState.allow_reconfiguration;
    wlr_output_state_finish(&frameState);
    switch (commitResult) {
    case RenderedStateCommitResult::Committed:
      return FormatCommitResult::Committed;
    case RenderedStateCommitResult::CommitFailed:
      // wlroots refuses a non-blocking commit while the previous page flip is pending. That is transient, so
      // retry at the next frame boundary; a commit that fails again there takes the normal fallbacks.
      if (m_output->enabled && m_pageFlipRetry.shouldDefer(m_output->frame_pending, modesetAllowed)) {
        *deferredForPageFlip = true;
        return FormatCommitResult::Retry;
      }
      return FormatCommitResult::Rejected;
    case RenderedStateCommitResult::BuildFailed:
    case RenderedStateCommitResult::MissingBuffer:
      return FormatCommitResult::Retry;
    }
    return FormatCommitResult::Retry;
  }

  bool Output::configuredVrrEnabled() const {
    const OutputRule* rule = outputRule();
    const VrrMode outputMode = rule != nullptr ? rule->vrr : VrrMode::Disabled;
    const bool fullscreen =
        outputMode == VrrMode::FullscreenAny ? hasFullscreenViewOnAnyWorkspace() : hasFullscreenView();

    std::optional<VrrMode> focusedMode;
    bool focusedFullscreen = false;
    if (wlr_surface* surface = m_server->seat()->wlr()->keyboard_state.focused_surface) {
      if (View* view = View::fromSurface(surface); view != nullptr && view->mapped() && view->currentOutput() == this) {
        focusedMode = view->resolvedRules().vrr;
        focusedFullscreen = view->currentFullscreen() || view->scheduledFullscreen();
      }
    }
    return effectiveVrrEnabled(outputMode, fullscreen, focusedMode, focusedFullscreen);
  }

  bool Output::hasFullscreenView(const View* ignored) const {
    return holdsFullscreenView(m_workspaceGroup != nullptr ? m_workspaceGroup->active() : nullptr, ignored);
  }

  bool Output::hasFullscreenViewOnAnyWorkspace() const {
    if (m_workspaceGroup == nullptr) {
      return false;
    }
    for (size_t index = 0; index < m_workspaceGroup->workspaceCount(); ++index) {
      if (holdsFullscreenView(m_workspaceGroup->workspaceAt(index))) {
        return true;
      }
    }
    return false;
  }

  // Only a fullscreen box spanning the output lifts the fullscreen root above the shell's top layers. An unrevealed
  // tiled fullscreen view stays in its column, so it must not cover the panels.
  bool Output::fullscreenCoversOutput() const {
    const Workspace* workspace = m_workspaceGroup != nullptr ? m_workspaceGroup->active() : nullptr;
    const wlr_box box = layoutBox();
    return workspace != nullptr
        && box.width > 0
        && box.height > 0
        && std::ranges::any_of(workspace->allViews(), [&box](const View* view) {
             const wlr_fbox fullscreen = view->fractionalPresentedBox();
             return view->mapped()
                 && (view->layoutFullscreen() || view->currentFullscreen())
                 && view->presented()
                 && fullscreen.x <= box.x
                 && fullscreen.y <= box.y
                 && fullscreen.x + fullscreen.width >= box.x + box.width
                 && fullscreen.y + fullscreen.height >= box.y + box.height;
           });
  }

  bool Output::autoHdrEligible(const View* view) const {
    if (view == nullptr
        || !view->mapped()
        || !view->onActiveWorkspace()
        || view->currentOutput() != this
        || (!view->layoutFullscreen() && !view->currentFullscreen())) {
      return false;
    }
    return m_server->surfaceTreeHdrDescription(view->rootSurface()) != nullptr;
  }

  View* Output::findAutoHdrCandidate() const {
    const auto candidate =
        std::ranges::find_if(m_server->views(), [this](const auto& view) { return autoHdrEligible(view.get()); });
    return candidate != m_server->views().end() ? candidate->get() : nullptr;
  }

  void Output::updateHdr() {
    const HdrMode mode = hdrMode();
    if (mode == HdrMode::Fullscreen) {
      m_autoHdrOwner = nullptr;
      m_fullscreenHdrRequested = hasFullscreenView();
    } else if (mode == HdrMode::Auto) {
      m_fullscreenHdrRequested = false;
      if (!autoHdrEligible(m_autoHdrOwner)) {
        m_autoHdrOwner = findAutoHdrCandidate();
      }
    } else {
      m_fullscreenHdrRequested = false;
      m_autoHdrOwner = nullptr;
    }

    if (m_hdrTransition.pending(m_output->enabled, hdrRequested())) {
      scheduleFullFrame();
    }
    m_server->updateColorPreferences();
  }

  void Output::forgetHdrView(const View* view) {
    if (hdrMode() == HdrMode::Fullscreen && !hasFullscreenView(view)) {
      m_fullscreenHdrRequested = false;
    }
    if (m_autoHdrOwner == view) {
      m_autoHdrOwner = nullptr;
    }
    if (m_hdrTransition.pending(m_output->enabled, hdrRequested())) {
      scheduleFullFrame();
    }
    m_server->updateColorPreferences();
  }

  void Output::updateVrr() {
    // A disabled output picks up VRR from applyConfiguredState when it is enabled again.
    if (!m_output->adaptive_sync_supported || !m_output->enabled) {
      return;
    }
    const bool currentlyEnabled = m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    if (!m_vrrTransition.shouldTry(configuredVrrEnabled(), currentlyEnabled)) {
      return;
    }
    // Apply with the next frame commit: a separate commit supersedes the pending page flip, and wlroots then never
    // resolves that frame's presentation feedback, stalling clients that pace on it.
    m_vrrPending = true;
    wlr_output_schedule_frame(m_output);
  }

  wlr_output_layout_output* Output::addToLayout() {
    const OutputRule* rule = outputRule();
    if (rule != nullptr && rule->position) {
      return wlr_output_layout_add(m_server->outputLayout(), m_output, (*rule->position)[0], (*rule->position)[1]);
    }
    auto* layout = m_server->outputLayout();
    // wlroots places automatic heads in list order. Reinsert a disabled head before its original
    // right neighbour so a rollback preserves both the order and future automatic reflow (output/preview).
    if (m_preview && m_preview->restoring && m_preview->automaticX && !wlr_output_layout_get(layout, m_output)) {
      wlr_output_layout_output* next = nullptr;
      wl_list_for_each(next, &layout->outputs, link) {
        const auto* other = m_server->outputFromWlr(next->output);
        if (other && other->m_preview && other->m_preview->automaticX > m_preview->automaticX) {
          auto* restored = wlr_output_layout_add(layout, m_output, *m_preview->automaticX, next->y);
          wl_list_remove(&restored->link);
          wl_list_insert(next->link.prev, &restored->link);
          break;
        }
      }
    }
    return wlr_output_layout_add_auto(layout, m_output);
  }

  std::array<int, 2> Output::configuredPosition() const {
    const OutputRule* rule = outputRule();
    if (rule != nullptr && rule->position) {
      return *rule->position;
    }
    // Where wlr_output_layout_add_auto would place it: right of the rightmost
    // manually placed output, after any outputs already placed automatically.
    int x = INT_MIN;
    int y = 0;
    wlr_output_layout_output* placed = nullptr;
    wl_list_for_each(placed, &m_server->outputLayout()->outputs, link) {
      int width = 0;
      int height = 0;
      wlr_output_effective_resolution(placed->output, &width, &height);
      if (placed->output != m_output && !placed->auto_configured && placed->x + width > x) {
        x = placed->x + width;
        y = placed->y;
      }
    }
    if (x == INT_MIN) {
      x = 0;
    }
    wl_list_for_each(placed, &m_server->outputLayout()->outputs, link) {
      if (placed->output != m_output && placed->auto_configured) {
        int width = 0;
        int height = 0;
        wlr_output_effective_resolution(placed->output, &width, &height);
        x += width;
      }
    }
    return {x, y};
  }

  void Output::stageConfiguredHead(wlr_output_head_v1_state& head) const {
    const OutputRule* rule = outputRule();
    const ConfiguredModeChoice choice = chooseConfiguredMode(m_output, rule, m_server->loginSession());
    if (choice.mode != nullptr) {
      head.mode = choice.mode;
    } else if (choice.custom) {
      head.mode = nullptr;
      head.custom_mode.width = choice.spec->width;
      head.custom_mode.height = choice.spec->height;
      head.custom_mode.refresh = choice.spec->refreshMHz;
    }
    if (rule != nullptr && rule->scale) {
      head.scale = static_cast<float>(*rule->scale);
    } else if (m_appliedConfiguredScale) {
      head.scale = m_defaultScale;
    }
    if (rule != nullptr && rule->transform) {
      head.transform = static_cast<wl_output_transform>(*rule->transform);
    }
    const std::array<int, 2> position = configuredPosition();
    head.x = position[0];
    head.y = position[1];
  }

  bool Output::applyOutputState() {
    const bool restoring = m_preview && m_preview->restoring;
    m_runtimeSdrWhite = restoring ? m_preview->sdrWhite : std::nullopt;
    const bool previousDesktopEnabled = m_desktopEnabled;
    const bool previousDpmsOff = m_dpmsOff;
    m_desktopEnabled = configuredEnabled();
    if (restoring) {
      m_dpmsOff = m_preview->dpmsOff;
    } else if (m_desktopEnabled != previousDesktopEnabled) {
      // Logical disablement subsumes DPMS. A later logical enable must power
      // the connector on instead of reviving it in a stale DPMS-off state.
      m_dpmsOff = false;
    }
    const HdrMode nextHdrMode = hdrMode();
    if (nextHdrMode == HdrMode::Auto) {
      m_fullscreenHdrRequested = false;
      if (!autoHdrEligible(m_autoHdrOwner)) {
        m_autoHdrOwner = findAutoHdrCandidate();
      }
    } else if (nextHdrMode == HdrMode::Fullscreen) {
      m_autoHdrOwner = nullptr;
      m_fullscreenHdrRequested = hasFullscreenView();
    } else {
      m_autoHdrOwner = nullptr;
      m_fullscreenHdrRequested = false;
    }
    if (!applyConfiguredState()) {
      m_desktopEnabled = previousDesktopEnabled;
      m_dpmsOff = previousDpmsOff;
      return false;
    }
    if (desktopEnabled()) {
      wlr_output_layout_output* layoutOutput = addToLayout();
      // Re-bind the scene output after a disable removed it from the layout.
      // No-op while it is still bound.
      wlr_scene_output_layout_add_output(m_server->sceneLayout(), layoutOutput, m_sceneOutput);
    } else {
      wlr_output_layout_remove(m_server->outputLayout(), m_output);
    }
    applyOutputEffects();
    markDirty(Dirty::LayerArrange | Dirty::Banner);
    if (m_server->sessionLocked()) {
      m_server->updateLockBlank();
    }
    if (SessionLock* lock = m_server->sessionLock()) {
      lock->handleOutputStateChanged(*this);
    }
    wlr_output_schedule_frame(m_output);
    return true;
  }

  void Output::adoptOutputManagerEnabled(bool enabled) {
    const bool wasDesktopEnabled = m_desktopEnabled;
    m_desktopEnabled = enabled;
    if (!enabled && shouldDeferScratchRetirement()) {
      armScratchRetirementIdle();
    }
    if (!enabled || !wasDesktopEnabled) {
      // A logical disable is not a pending DPMS request. Re-enabling through
      // output management must therefore bring the connector up.
      m_dpmsOff = false;
    }
  }

  void Output::applyOutputManagerLayout(int x, int y) {
    if (desktopEnabled()) {
      wlr_output_layout_output* layoutOutput = wlr_output_layout_add(m_server->outputLayout(), m_output, x, y);
      wlr_scene_output_layout_add_output(m_server->sceneLayout(), layoutOutput, m_sceneOutput);
    } else {
      wlr_output_layout_remove(m_server->outputLayout(), m_output);
    }
    applyOutputEffects();
    handleExternalConfigChange();
    kLog.info(
        "output '{}': {} by output management, power {}", m_output->name, desktopEnabled() ? "enabled" : "disabled",
        m_output->enabled ? "on" : "off"
    );
    if (SessionLock* lock = m_server->sessionLock()) {
      lock->handleOutputStateChanged(*this);
    }
  }

  bool Output::setPowered(bool powered) {
    if (!desktopEnabled()) {
      return false;
    }
    const bool dpmsOff = !powered;
    if (m_dpmsOff == dpmsOff && (dpmsOff || m_output->enabled)) {
      return true;
    }

    const bool previous = m_dpmsOff;
    m_dpmsOff = dpmsOff;
    bool restored = powered && !m_output->enabled ? restoreAfterRecovery() : applyConfiguredState();
#ifdef UMBRIEL_HARNESS
    if (restored && powered && m_simulatedFrameFailures > 0) {
      --m_simulatedFrameFailures;
      restored = false;
    }
#endif
    if (!restored) {
      if (powered) {
        // Keep the requested power state so the output-level recovery includes this output. The failed commit left the
        // hardware in an unusable state, but the desktop membership and its workspaces remain untouched.
        m_dpmsOff = false;
        kLog.warn("output '{}': failed to restore power; scheduling output recovery", m_output->name);
        if (m_output->enabled) {
          requestRecovery();
        } else {
          scheduleRecoveryRetry();
        }
      } else {
        m_dpmsOff = previous;
      }
      return false;
    }
    m_recovery.reset();
    m_pendingRecovery = OutputRecoveryAction::None;
    cancelRecoveryRetry();
    applyOutputEffects();

    if (powered) {
      m_gammaDirty = true;
      markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
      if (m_server->sessionLocked()) {
        m_server->updateLockBlank();
      }
      wlr_output_schedule_frame(m_output);
      m_server->scheduleDisplacedViewRestore();
    }
    if (SessionLock* lock = m_server->sessionLock()) {
      lock->handleOutputStateChanged(*this);
    }
    m_server->updateOutputManagerConfig();
    return true;
  }

#ifdef UMBRIEL_HARNESS
  void Output::failNextFramesForTest(unsigned count) {
    m_simulatedFrameFailures = count;
    scheduleFullFrame();
  }

  void Output::failNextRestoresForTest(unsigned count) { m_simulatedRestoreFailures = count; }

  void Output::setSyntheticPlaneCursorForTest(
      double x, double y, bool visible, std::uintptr_t image, int width, int height, int hotspotX, int hotspotY
  ) {
    m_syntheticPlaneCursor = CursorPlaneState{
        .valid = false,
        .enabled = true,
        .visible = visible,
        .x = x,
        .y = y,
        .width = width,
        .height = height,
        .hotspot_x = hotspotX,
        .hotspot_y = hotspotY,
        .image = reinterpret_cast<const void*>(image),
    };
  }
#endif

  bool Output::sampleCursorPlaneMotion(CursorPlaneState& previous) {
    if (m_output == nullptr || m_sceneOutput == nullptr) {
      return false;
    }
    const wlr_output_cursor* plane = m_output->hardware_cursor;
    CursorPlaneState now{
        .valid = false,
        .enabled = plane != nullptr && plane->enabled,
        .visible = plane != nullptr && plane->visible,
        .x = plane != nullptr ? plane->x : 0,
        .y = plane != nullptr ? plane->y : 0,
        .width = plane != nullptr ? static_cast<int>(plane->width) : 0,
        .height = plane != nullptr ? static_cast<int>(plane->height) : 0,
        .hotspot_x = plane != nullptr ? plane->hotspot_x : 0,
        .hotspot_y = plane != nullptr ? plane->hotspot_y : 0,
        .image = plane != nullptr ? m_output->cursor_front_buffer : nullptr,
    };
#ifdef UMBRIEL_HARNESS
    if (m_syntheticPlaneCursor.has_value()) {
      now = *m_syntheticPlaneCursor;
    }
#endif
    // Keep tracking the plane even without a recorder. A deferred move restores the old
    // sample so a capture starting before the next flip still sees both cursor boxes.
    if (!cursorPlaneAdvance(&m_lastCursorPlane, now, &previous)) {
      return false;
    }
    // Past this point the transition is real, so the sweep over live capture
    // sessions is worth its cost; on a stationary cursor it never runs.
    if (!needsCursorCapturePacing()) {
      return cursorPlaneOnlyMoved(previous, now);
    }
    const CursorPlaneDamage damage = cursorPlaneDamageFor(&previous, &now);
    if (damage.has_leave) {
      wlr_scene_output_damage_box(m_sceneOutput, &damage.leave_box);
    }
    if (damage.has_enter) {
      wlr_scene_output_damage_box(m_sceneOutput, &damage.enter_box);
    }
    return false;
  }

  bool Output::needsCursorCapturePacing() const {
    if (m_output == nullptr) {
      return false;
    }
    // Only an output whose capture source carries a live cursor-metadata
    // session is paced. The session bookkeeping and the source mapping live
    // in Server; screencopy never registers there.
    return m_server->hasCopyCaptureFor(m_output);
  }

  void Output::applyCursorConfig() {
    const bool lockSoftwareCursor = !config().input.cursor.hardwareCursor;
    if (lockSoftwareCursor == m_softwareCursorLocked) {
      return;
    }
    wlr_output_lock_software_cursors(m_output, lockSoftwareCursor);
    m_softwareCursorLocked = lockSoftwareCursor;
    // Locking drops the plane and unlocking brings it back wherever the cursor
    // happens to be; neither is a transition a recorder should see, so discard
    // the snapshot and let the next sample re-seed it.
    m_lastCursorPlane = {};
    m_vrrCursorPacing = {};
    wlr_output_schedule_frame(m_output);
  }

  void Output::handleExternalConfigChange() {
    // Mode changes can drop the DRM gamma LUT; re-apply on the next frame.
    m_gammaDirty = true;
    updateHdrAvailability();
    m_server->updateColorPreferences();
    markDirty(Dirty::LayerArrange);
    wlr_output_schedule_frame(m_output);
  }

  void Output::notifySurfaceScaleIter(wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
    const auto* self = static_cast<Output*>(data);
    if (surface == nullptr || self == nullptr || self->m_output == nullptr) {
      return;
    }
    wlr_fractional_scale_v1_notify_scale(surface, self->m_output->scale);
    wlr_surface_set_preferred_buffer_scale(surface, static_cast<int32_t>(std::ceil(self->m_output->scale)));
  }

  void Output::initRender() {
    wlr_allocator* allocator = m_server->allocator();
    wlr_renderer* renderer = m_server->renderer();
#if UMBRIEL_HAS_DRM_BACKEND
    // The display GPU may not be able to import a readback target allocated on the renderer's GPU.
    // Decided per GPU, not per output: a disabled output may have no CRTC to report its formats yet,
    // and the routing allocator sends only readback targets to the display GPU.
    if (wlr_output_is_drm(m_output) && wlr_drm_backend_get_parent(m_output->backend) != nullptr) {
      allocator = m_server->displayGpuAllocator(m_output->backend);
      if (allocator == nullptr) {
        kLog.error("output '{}': failed to create its readback allocator", m_output->name);
        return;
      }
    }
#endif
    if (!wlr_output_init_render(m_output, allocator, renderer)) {
      kLog.error("output '{}': failed to initialize rendering", m_output->name);
    }
  }

  Output::~Output() {
    clearStartupFrame();
    m_server->unregisterAnimatable(m_zoom.get());
    if (m_backgroundPopupUpdate.link.next != nullptr) {
      wl_list_remove(&m_backgroundPopupUpdate.link);
      m_backgroundPopupUpdate.link.next = nullptr;
    }
    if (m_backgroundUpdate.link.next != nullptr) {
      wl_list_remove(&m_backgroundUpdate.link);
      m_backgroundUpdate.link.next = nullptr;
    }
    if (m_frameRetryTimer != nullptr) {
      wl_event_source_remove(m_frameRetryTimer);
      m_frameRetryTimer = nullptr;
    }
    if (m_recoveryIdle != nullptr) {
      wl_event_source_remove(m_recoveryIdle);
      m_recoveryIdle = nullptr;
    }
    if (m_recoveryRetryTimer != nullptr) {
      wl_event_source_remove(m_recoveryRetryTimer);
      m_recoveryRetryTimer = nullptr;
    }
    if (m_effectFrameTimer != nullptr) {
      wl_event_source_remove(m_effectFrameTimer);
      m_effectFrameTimer = nullptr;
    }
    if (m_directScanoutTimer != nullptr) {
      wl_event_source_remove(m_directScanoutTimer);
      m_directScanoutTimer = nullptr;
    }
    if (m_scratchRetirementIdle != nullptr) {
      wl_event_source_remove(m_scratchRetirementIdle);
      m_scratchRetirementIdle = nullptr;
    }
    if (m_animationRenderLocked) {
      wlr_output_lock_attach_render(m_output, false);
      m_animationRenderLocked = false;
    }
    if (m_softwareCursorLocked) {
      wlr_output_lock_software_cursors(m_output, false);
      m_softwareCursorLocked = false;
    }
    if (m_output != nullptr && m_output->data == this) {
      m_output->data = nullptr;
    }
    if (m_frame.link.next != nullptr) {
      wl_list_remove(&m_frame.link);
      wl_list_remove(&m_requestState.link);
      wl_list_remove(&m_present.link);
      wl_list_remove(&m_destroy.link);
    }
    // Workspace destructors reparent leftover views onto the server trees, so the group has to go before the roots it
    // hangs under.
    m_workspaceGroup.reset();
    for (wlr_scene_tree*& layerTree : m_layerTrees) {
      if (layerTree != nullptr) {
        wlr_scene_node_destroy(&layerTree->node);
        layerTree = nullptr;
      }
    }
    for (wlr_scene_tree*& popupTree : m_layerPopupTrees) {
      if (popupTree != nullptr) {
        wlr_scene_node_destroy(&popupTree->node);
        popupTree = nullptr;
      }
    }
    if (m_optimizedBlur != nullptr) {
      wlr_scene_node_destroy(&m_optimizedBlur->node);
      m_optimizedBlur = nullptr;
    }
    for (wlr_scene_tree* root : {m_viewRoot, m_fullscreenRoot, m_pinnedRoot}) {
      if (root != nullptr) {
        wlr_scene_node_destroy(&root->node);
      }
    }
    m_viewRoot = nullptr;
    m_fullscreenRoot = nullptr;
    m_pinnedRoot = nullptr;
  }

  wlr_scene_tree* Output::layerTree(uint32_t layer) const {
    if (layer >= kLayerCount) {
      return m_layerTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP];
    }
    return m_layerTrees[layer];
  }

  wlr_scene_tree* Output::layerPopupTree(uint32_t layer) const {
    assert(layer < kLayerCount);
    return m_layerPopupTrees[layer];
  }

  void Output::arrangeLayer(wlr_scene_tree* tree, const wlr_box* fullArea, wlr_box* usableArea, bool exclusive) {
    wlr_scene_node* node = nullptr;
    wl_list_for_each(node, &tree->children, link) {
      SceneNode* sceneNode = sceneNodeFrom(node->data);
      if (sceneNode == nullptr || sceneNode->kind != SceneNodeKind::LayerSurface) {
        continue;
      }
      auto* layerSurface = static_cast<LayerSurface*>(sceneNode);
      if (layerSurface->scene() == nullptr) {
        continue;
      }
      wlr_layer_surface_v1* surface = layerSurface->layerSurface();
      if (surface == nullptr || !surface->initialized) {
        continue;
      }
      // Only exclusive_zone > 0 participates in the exclusive pass.
      if ((surface->current.exclusive_zone > 0) != exclusive) {
        continue;
      }
      wlr_scene_layer_surface_v1_configure(layerSurface->scene(), fullArea, usableArea);
      layerSurface->syncBackdrop(true);
    }
  }

  void Output::arrangeLayers() {
    wlr_box outputArea{};
    wlr_output_effective_resolution(m_output, &outputArea.width, &outputArea.height);
    if (outputArea.width <= 0 || outputArea.height <= 0) {
      m_arrangedUsableArea = {};
      return;
    }

    m_startupFrame.place({m_sceneOutput->x, m_sceneOutput->y, outputArea.width, outputArea.height});
    int physicalWidth = 0;
    int physicalHeight = 0;
    wlr_output_transformed_resolution(m_output, &physicalWidth, &physicalHeight);
    const wlr_box layerArea = {
        .x = 0,
        .y = 0,
        .width = static_cast<int>(std::ceil(static_cast<double>(physicalWidth) / m_output->scale)),
        .height = static_cast<int>(std::ceil(static_cast<double>(physicalHeight) / m_output->scale)),
    };
    // All anchors must reach the same perimeter as shell materials at fractional scales (layout/struts).
    wlr_box usableArea = layerArea;

    // Exclusive first, overlay down to background so higher layers win the zone.
    static constexpr uint32_t kExclusiveOrder[] = {
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
    };
    for (uint32_t layer : kExclusiveOrder) {
      arrangeLayer(m_layerTrees[layer], &layerArea, &usableArea, true);
    }
    for (uint32_t layer : kExclusiveOrder) {
      arrangeLayer(m_layerTrees[layer], &layerArea, &usableArea, false);
    }
    // Apply only the reservations, not the extra layer coverage, to the window layout.
    usableArea.width = std::max(0, usableArea.width - (layerArea.width - outputArea.width));
    usableArea.height = std::max(0, usableArea.height - (layerArea.height - outputArea.height));
    // A decorative frame constrains windows, not the shell's own panels or input shields.
    shellMaterial::reserve(*this, outputArea, usableArea);
    updateOptimizedBlur(outputArea);

    // Layer trees are output-local; pin them to the scene-output origin. They are clipped to the output like the
    // content roots below, so a layer surface (or its popup) larger than its output, or pushed past an edge by its
    // margins, never renders on, or takes input from, a neighbouring output. The clip is the rounded-up layerArea the
    // surfaces are configured against, so at fractional scales a full-output layer still covers the last physical row.
    for (auto& m_layerTree : m_layerTrees) {
      wlr_scene_node_set_position(&m_layerTree->node, m_sceneOutput->x, m_sceneOutput->y);
      wlr_scene_tree_set_clip(m_layerTree, &layerArea);
    }
    for (auto* popupTree : m_layerPopupTrees) {
      wlr_scene_node_set_position(&popupTree->node, m_sceneOutput->x, m_sceneOutput->y);
      wlr_scene_tree_set_clip(popupTree, &layerArea);
    }

    // Content roots are clipped to this output's layout box, not repositioned: views are laid out in layout
    // coordinates. A disabled output never gets here (outputArea is empty above), and its workspaces have already been
    // evacuated, so the stale clip it keeps has nothing under it.
    const wlr_box outputBox = {
        .x = m_sceneOutput->x,
        .y = m_sceneOutput->y,
        .width = outputArea.width,
        .height = outputArea.height,
    };
    for (wlr_scene_tree* root : {m_viewRoot, m_fullscreenRoot, m_pinnedRoot}) {
      wlr_scene_tree_set_clip(root, &outputBox);
    }

    // Keep the usable area output-local so layout moves take effect immediately,
    // without waiting for the next layer arrangement.
    m_localUsableArea = usableArea;
    m_arrangedLayoutX = m_sceneOutput->x;
    m_arrangedLayoutY = m_sceneOutput->y;

    if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
      scratchpad->refreshOutputGeometry(this);
    }

    m_server->scheduleIpcLayersEvent();
    const wlr_box layoutUsableArea = this->usableArea();
    // A workspace arrange is unanimated, so running it for a layer that reserves nothing (an OSD) would land an
    // in-flight scroll at once.
    const wlr_box& arranged = m_arrangedUsableArea;
    if (layoutUsableArea.x != arranged.x
        || layoutUsableArea.y != arranged.y
        || layoutUsableArea.width != arranged.width
        || layoutUsableArea.height != arranged.height) {
      m_arrangedUsableArea = layoutUsableArea;
      m_server->scheduleIpcOutputsEvent();
      markDirty(Dirty::QuitConfirm);
      kLog.debug(
          "{} usable={}x{}+{}+{}", m_output->name, layoutUsableArea.width, layoutUsableArea.height, layoutUsableArea.x,
          layoutUsableArea.y
      );
      if (m_workspaceGroup != nullptr && m_workspaceGroup->active() != nullptr) {
        m_workspaceGroup->active()->markArrange(false);
      }
    }
  }

  void Output::updateOptimizedBlur(const wlr_box& fullArea) {
    const auto& blur = config().appearance.blur;
    if (!blur.enabled || !config().optimizedBlurNeeded()) {
      if (m_optimizedBlur != nullptr) {
        wlr_scene_node_destroy(&m_optimizedBlur->node);
        m_optimizedBlur = nullptr;
      }
      if (!blur.enabled) {
        fx_renderer_clear_output_effect_buffers(m_output);
      }
      return;
    }

    if (m_optimizedBlur == nullptr) {
      m_optimizedBlur = wlr_scene_optimized_blur_create(
          m_server->sceneRoots().shellLayer(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND), fullArea.width, fullArea.height
      );
      if (m_optimizedBlur == nullptr) {
        return;
      }
    }

    const bool changed = m_optimizedBlur->node.x != m_sceneOutput->x
        || m_optimizedBlur->node.y != m_sceneOutput->y
        || m_optimizedBlur->width != fullArea.width
        || m_optimizedBlur->height != fullArea.height;
    wlr_scene_node_set_enabled(&m_optimizedBlur->node, true);
    wlr_scene_node_set_position(&m_optimizedBlur->node, m_sceneOutput->x, m_sceneOutput->y);
    wlr_scene_optimized_blur_set_size(m_optimizedBlur, fullArea.width, fullArea.height);
    if (changed) {
      wlr_scene_optimized_blur_mark_dirty(m_optimizedBlur);
    }
  }

  void Output::markBlurBackgroundDirty() {
    if (m_optimizedBlur != nullptr && !m_optimizedBlur->dirty) {
      wlr_scene_optimized_blur_mark_dirty(m_optimizedBlur);
    }
  }

  void Output::onGammaChanged(wlr_gamma_control_v1* control) {
    updateSceneHdrWhitePoint(control);
    if (hdrActive()) {
      // The scene applies the requested white point before PQ encoding.
      // Keep the full table for SDR instead of applying it to PQ values.
      m_gammaDirty = false;
      return;
    }
    // DRM gamma LUT upload is expensive; apply once on change, not every frame.
    m_gammaDirty = true;
    wlr_output_schedule_frame(m_output);
  }

  void Output::onFrame(wl_listener* listener, void* /*data*/) {
    Output* self;
    self = wl_container_of(listener, self, m_frame);
    self->handleFrame();
  }

  void Output::onBackgroundUpdate(wl_listener* listener, void* /*data*/) {
    Output* self;
    self = wl_container_of(listener, self, m_backgroundUpdate);
    self->markBlurBackgroundDirty();
  }

  void Output::onBackgroundPopupUpdate(wl_listener* listener, void* /*data*/) {
    Output* self = wl_container_of(listener, self, m_backgroundPopupUpdate); // NOLINT(modernize-use-auto)
    self->markBlurBackgroundDirty();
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

  int Output::onFrameRetryTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    if (outputFrameAllowed(self->m_server->stopping(), self->m_server->session())) {
      wlr_output_schedule_frame(self->m_output);
    }
    return 0;
  }

  Output::SceneCommit::SceneCommit(Output& output, const wlr_output_state& state) : m_output(output) {
    wl_list_init(&m_commit.link);
    if ((state.committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state.buffer == nullptr) {
      return;
    }
    // The submitted state owns the buffer for this scope. Snapshot the decision before commit callbacks can change
    // the scene, and avoid attributing a later cursor or metadata commit to an earlier failed scene build.
    m_buffer = state.buffer;
    m_state = output.builtDirectScanout(m_surface);
    m_commit.notify = onCommit;
    wl_signal_add(&output.m_output->events.commit, &m_commit);
  }

  Output::SceneCommit::~SceneCommit() { wl_list_remove(&m_commit.link); }

  void Output::SceneCommit::onCommit(wl_listener* listener, void* data) {
    SceneCommit* self;
    self = wl_container_of(listener, self, m_commit);
    const auto* event = static_cast<wlr_output_event_commit*>(data);
    if ((event->state->committed & WLR_OUTPUT_STATE_BUFFER) == 0 || event->state->buffer != self->m_buffer) {
      return;
    }
    self->m_output.m_scanoutSurface.set(event->output->enabled ? self->m_surface.surface() : nullptr);
    self->m_output.recordDirectScanout(self->m_state, event->output->commit_seq);
    // A synchronous backend attempt can account for this built buffer only once.
    wl_list_remove(&self->m_commit.link);
    wl_list_init(&self->m_commit.link);
  }

  DirectScanoutState Output::builtDirectScanout(ScanoutSurface& candidate) const {
    const wlr_scene_direct_scanout_status status = wlr_scene_output_direct_scanout_status(m_sceneOutput);
    DirectScanoutState state;
    state.active = status == WLR_SCENE_DIRECT_SCANOUT_ACTIVE;
    state.reason = directScanoutReason(status);
    if (wlr_scene_buffer* buffer = wlr_scene_output_direct_scanout_buffer(m_sceneOutput)) {
      wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
      if (sceneSurface != nullptr) {
        candidate.set(sceneSurface->surface);
      }
      const View* view =
          sceneSurface != nullptr ? View::fromSurface(wlr_surface_get_root_surface(sceneSurface->surface)) : nullptr;
      if (view != nullptr) {
        state.windowId = view->extForeignIdentifier() != nullptr ? view->extForeignIdentifier() : "";
        state.appId = view->appId() != nullptr ? view->appId() : "";
        state.title = view->title() != nullptr ? view->title() : "";
      }
    }
    return state;
  }

  void Output::recordDirectScanout(const DirectScanoutState& state, uint32_t commitSeq) {
    // Restarting the wait on every change settles only a state that held for the whole interval.
    const DirectScanoutTracker::Observation observation = m_directScanout.recordCommit(state, commitSeq);
    if (observation != DirectScanoutTracker::Observation::Unchanged && m_directScanoutTimer != nullptr) {
      const bool pending = observation == DirectScanoutTracker::Observation::Pending;
      wl_event_source_timer_update(m_directScanoutTimer, pending ? DirectScanoutTracker::kSettleMs : 0);
    }
  }

  int Output::onDirectScanoutTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    if (!self->m_directScanout.settle()) {
      return 0;
    }
    const DirectScanoutState& state = self->m_directScanout.settled();
    if (self->m_directScanout.settledChangeIsNotable()) {
      if (state.active) {
        kLog.info(
            "output '{}': direct scanout on ({} \"{}\")", self->m_output->name,
            state.appId.empty() ? "unknown" : state.appId, state.title
        );
      } else {
        kLog.info("output '{}': direct scanout off ({})", self->m_output->name, state.reason);
      }
    }
    self->m_server->scheduleIpcOutputsEvent();
    return 0;
  }

  void Output::armFrameRetry() {
    if (m_frameRetryTimer != nullptr && outputFrameAllowed(m_server->stopping(), m_server->session())) {
      wl_event_source_timer_update(m_frameRetryTimer, frameRetryDelayMs(m_failedFrameCommits));
      ++m_failedFrameCommits;
      if (m_failedFrameCommits == kModesetAfterFailedFrames) {
        m_pageFlipRetry.defer(false);
      } else if (m_failedFrameCommits >= kStalledAfterFailedFrames) {
        if (m_failedFrameCommits == kStalledAfterFailedFrames) {
          kLog.warn("output '{}': still cannot show frames after allowing a modeset", m_output->name);
          if (SessionLock* lock = m_server->sessionLock(); lock != nullptr && m_server->loginSession()) {
            lock->handleOutputStateChanged(*this);
          }
        }
        requestRecovery();
      }
    }
  }

  void Output::requestRecovery() {
    if (m_server->stopping() || !desktopEnabled() || m_dpmsOff) {
      return;
    }
    if (m_recoveryIdle != nullptr || m_pendingRecovery != OutputRecoveryAction::None || m_recoveryRetryPending) {
      return;
    }
    const OutputRecoveryAction action = m_recovery.actionOnStall(monotonicNowMsec());
    if (action == OutputRecoveryAction::None) {
      return;
    }
#ifdef UMBRIEL_HARNESS
    m_simulatedFrameFailures = 0;
#endif
    m_pendingRecovery = action;
    if (m_frameRetryTimer != nullptr) {
      wl_event_source_timer_update(m_frameRetryTimer, 0);
    }
    m_recoveryIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_server->display()), onRecoveryIdle, this);
    if (m_recoveryIdle == nullptr) {
      kLog.error("output '{}': could not defer output recovery", m_output->name);
      m_pendingRecovery = OutputRecoveryAction::None;
      m_server->requestOutputRendererRecovery();
    }
  }

  void Output::onRecoveryIdle(void* data) {
    auto* self = static_cast<Output*>(data);
    self->m_recoveryIdle = nullptr;
    if (self->m_server->stopping()) {
      self->m_pendingRecovery = OutputRecoveryAction::None;
      return;
    }
    if (!self->desktopEnabled() || self->m_dpmsOff) {
      self->m_pendingRecovery = OutputRecoveryAction::None;
      self->m_recovery.reset();
      self->cancelRecoveryRetry();
      return;
    }
    if (!outputFrameAllowed(false, self->m_server->session())) {
      self->scheduleRecoveryRetry();
      return;
    }

    const OutputRecoveryAction action = std::exchange(self->m_pendingRecovery, OutputRecoveryAction::None);
    if (action == OutputRecoveryAction::ResetOutput) {
      kLog.warn("output '{}': cycling the stalled output", self->m_output->name);
      if (self->recoverOutputBackend()) {
        return;
      }
      if (!outputFrameAllowed(false, self->m_server->session())) {
        self->m_pendingRecovery = OutputRecoveryAction::ResetOutput;
        self->scheduleRecoveryRetry();
        return;
      }
      if (self->m_recovery.escalateFailedReset(monotonicNowMsec()) == OutputRecoveryAction::RecreateRenderer) {
        kLog.warn("output '{}': output cycle failed; recreating renderer and allocator", self->m_output->name);
        self->m_server->requestOutputRendererRecovery();
      }
      return;
    }
    if (action == OutputRecoveryAction::RecreateRenderer) {
      kLog.warn("output '{}': cycling was not sufficient; recreating renderer and allocator", self->m_output->name);
      self->m_server->requestOutputRendererRecovery();
    }
  }

  void Output::retryRecoveryOnSessionActive() {
    if (m_server->stopping() || !desktopEnabled() || m_dpmsOff) {
      return;
    }
    if (m_recoveryIdle != nullptr) {
      return;
    }
    if (m_pendingRecovery != OutputRecoveryAction::None || m_recoveryRetryPending) {
      m_recoveryRetryPending = false;
      if (m_recoveryRetryTimer != nullptr) {
        wl_event_source_timer_update(m_recoveryRetryTimer, 0);
      }
    }
  }

  void Output::scheduleRecoveryRetry() {
    if (m_server->stopping() || m_recoveryRetryTimer == nullptr) {
      return;
    }
    m_recoveryRetryPending = true;
    wl_event_source_timer_update(m_recoveryRetryTimer, kRecoveryRetryDelayMs);
  }

  void Output::cancelRecoveryRetry() {
    m_recoveryRetryPending = false;
    if (m_recoveryRetryTimer != nullptr) {
      wl_event_source_timer_update(m_recoveryRetryTimer, 0);
    }
  }

  int Output::onRecoveryRetryTimer(void* data) {
    auto* self = static_cast<Output*>(data);
    self->m_recoveryRetryPending = false;
    if (self->m_server->stopping()) {
      return 0;
    }
    if (!self->desktopEnabled() || self->m_dpmsOff) {
      self->m_pendingRecovery = OutputRecoveryAction::None;
      self->m_recovery.reset();
      return 0;
    }
    if (!outputFrameAllowed(false, self->m_server->session())) {
      self->scheduleRecoveryRetry();
      return 0;
    }
    if (self->m_pendingRecovery != OutputRecoveryAction::None) {
      if (self->m_recoveryIdle == nullptr) {
        self->m_recoveryIdle =
            wl_event_loop_add_idle(wl_display_get_event_loop(self->m_server->display()), onRecoveryIdle, self);
      }
      if (self->m_recoveryIdle == nullptr) {
        self->m_pendingRecovery = OutputRecoveryAction::None;
        self->m_server->requestOutputRendererRecovery();
      }
      return 0;
    }

    kLog.warn("output '{}': retrying failed output restore", self->m_output->name);
    (void)self->restoreAfterRecovery();
    return 0;
  }

  bool Output::disableForRecovery() {
    if (!m_output->enabled) {
      return true;
    }
    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, false);
    const bool disabled = wlr_output_commit_state(m_output, &state);
    wlr_output_state_finish(&state);
    if (!disabled) {
      kLog.error("output '{}': failed to disable output for recovery", m_output->name);
    }
    return disabled;
  }

  bool Output::restoreAfterRecovery() {
    m_pageFlipRetry.reset();
    m_vrrTransition.reset();
    resetTearingState();
    bool simulated = false;
#ifdef UMBRIEL_HARNESS
    if (m_simulatedRestoreFailures > 0) {
      --m_simulatedRestoreFailures;
      simulated = true;
    }
#endif
    if (simulated || !applyConfiguredState(true, true)) {
      kLog.error("output '{}': failed to restore output after recovery", m_output->name);
      scheduleRecoveryRetry();
      return false;
    }
    m_failedFrameCommits = 0;
    m_recovery.recordRecoveryCommit(monotonicNowMsec());
    m_pendingRecovery = OutputRecoveryAction::None;
    cancelRecoveryRetry();
    applyOutputEffects();
    if (m_server->sessionLocked()) {
      m_server->updateLockBlank();
    }
    if (SessionLock* lock = m_server->sessionLock()) {
      lock->handleOutputStateChanged(*this);
    }
    scheduleFullFrame();
    return true;
  }

  bool Output::recoverOutputBackend() { return disableForRecovery() && restoreAfterRecovery(); }

  int Output::onEffectFrameTimer(void* data) {
    auto* output = static_cast<Output*>(data);
    output->m_effectFrameArmed = false;
    output->m_effectFrameDue = true;
    wlr_output_schedule_frame(output->m_output);
    return 0;
  }

  void Output::armEffectFrame(uint64_t nowMsec) {
    const uint64_t delay = effectFrameDelayMs(config().effects.maxFps, nowMsec, m_lastEffectFrameMsec);
    if (delay == 0) {
      disarmEffectFrame();
      m_effectFrameDue = true;
      wlr_output_schedule_frame(m_output);
      return;
    }
    if (m_effectFrameArmed) {
      return;
    }
    if (m_effectFrameTimer == nullptr) {
      m_effectFrameTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onEffectFrameTimer, this);
    }
    wl_event_source_timer_update(m_effectFrameTimer, static_cast<int>(delay));
    m_effectFrameArmed = true;
  }

  void Output::disarmEffectFrame() {
    if (m_effectFrameArmed) {
      wl_event_source_timer_update(m_effectFrameTimer, 0);
      m_effectFrameArmed = false;
    }
  }

  void Output::applyMode(int width, int height, int refreshMHz) {
    if (width <= 0 || height <= 0) {
      return;
    }

    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_custom_mode(&state, width, height, refreshMHz);
    if (!wlr_output_commit_state(m_output, &state)) {
      wlr_log(WLR_ERROR, "failed to commit output mode %dx%d for '%s'", width, height, m_output->name);
    } else {
      // Mode changes can drop the DRM gamma LUT; re-apply on the next frame.
      m_gammaDirty = true;
      m_vrrTransition.reset();
      // A mode change also rebuilds the SDR gamut transform so the supplied
      // scene transform is re-established from the current characterization.
      updateSdrGamutTransform(outputRule(), true);
      updateHdrAvailability();
      m_server->updateColorPreferences();
    }
    wlr_output_state_finish(&state);
    markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
    if (m_server->sessionLocked()) {
      m_server->updateLockBlank();
    }
    if (SessionLock* lock = m_server->sessionLock()) {
      lock->handleOutputStateChanged(*this);
    }
    wlr_output_schedule_frame(m_output);
  }

  bool Output::shouldDeferScratchRetirement() const {
    return m_scratchRetirementPending
        || m_scratchRetirementIdle != nullptr
        || m_server->windowCloseAnimationActiveFor(this);
  }

  void Output::scheduleScratchRetirement() {
    // Any output can finish the animation. Defer eviction until this output draws without the snapshot.
    m_scratchRetirementPending = true;
    if (!m_output->enabled) {
      armScratchRetirementIdle();
    } else if (!m_handlingFrame) {
      wlr_output_schedule_frame(m_output);
    }
  }

  void Output::armScratchRetirementIdle() {
    m_scratchRetirementPending = false;
    if (m_scratchRetirementIdle != nullptr) {
      return;
    }

    // A disabled output may never draw again. If enabled at dispatch, let any newer close finish first.
    m_scratchRetirementIdle = wl_event_loop_add_idle(
        wl_display_get_event_loop(m_server->display()),
        [](void* data) {
          auto* self = static_cast<Output*>(data);
          self->m_scratchRetirementIdle = nullptr;
          if (!self->m_output->enabled || !self->shouldDeferScratchRetirement()) {
            fx_renderer_retire_output_scratch(self->m_output);
          }
        },
        this
    );
  }

  void Output::scheduleFullFrame() {
    m_vrrCursorPacing = {};
    wlr_damage_ring_add_whole(&m_sceneOutput->damage_ring);
    wlr_output_schedule_frame(m_output);
  }

  void Output::markDirty(Dirty what) {
    m_dirty |= what;
    wlr_output_schedule_frame(m_output);
  }

  void Output::flushDirty() {
    UMBRIEL_ZONE("Output::flushDirty");
    Dirty pending = std::exchange(m_dirty, Dirty::None);
    // Order matters: exclusive zones define the usable area, the layout fills
    // it, and the chrome sits over the result.
    if (has(pending, Dirty::LayerArrange)) {
      arrangeLayers();
      // Changing the usable area makes the layout stale, so arrangeLayers marks it, after this set was taken. Take
      // again rather than let that wait a frame; the same holds for anything a later step records for a step further
      // down.
      pending |= std::exchange(m_dirty, Dirty::None);
    }
    if (has(pending, Dirty::LayerArrange | Dirty::ShellMaterial)) {
      shellMaterial::update(*this);
    }
    if (has(pending, Dirty::Layout) && m_workspaceGroup != nullptr) {
      m_workspaceGroup->flushArrange();
    }
    // Server-wide chrome is flushed by whichever output frames first; each step is idempotent and cheap.
    m_server->flushChrome(pending);
  }

  void Output::updateFullscreenStack() {
    if (m_server->sessionLocked() || (m_server->overview() != nullptr && m_server->overview()->active())) {
      return;
    }
    const bool above = fullscreenCoversOutput();
    wlr_scene_tree* parent =
        above ? m_server->sceneRoots().tree(SceneRoot::Fullscreen) : m_server->sceneRoots().tree(SceneRoot::Windows);
    if (m_fullscreenRoot->node.parent != parent) {
      wlr_scene_node_reparent(&m_fullscreenRoot->node, parent);
      if (!above) {
        wlr_scene_node_place_above(&m_fullscreenRoot->node, &m_viewRoot->node);
      }
    }
    if (above != m_fullscreenAboveTopLayer) {
      m_fullscreenAboveTopLayer = above;
      m_server->focus().refreshLayerFocus(this);
    }
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager()) {
      scratchpad->updateStacking();
    }
  }

  void Output::setTopLayerAboveScratchpad(bool above) {
    if (above == m_topLayerAboveScratchpad || m_layerTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP] == nullptr) {
      return;
    }
    m_topLayerAboveScratchpad = above;
    wlr_scene_tree* parent = above ? m_server->sceneRoots().tree(SceneRoot::ScratchpadChrome)
                                   : m_server->sceneRoots().shellLayer(ZWLR_LAYER_SHELL_V1_LAYER_TOP);
    wlr_scene_node_reparent(&m_layerTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP]->node, parent);
    wlr_scene_node_reparent(&m_layerPopupTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP]->node, parent);
    if (!above) {
      m_server->focus().refreshLayerFocus(this);
    }
  }

  void Output::applyWorkspaceReveal(wlr_scene_output_state_options& options) const {
    if (m_workspaceGroup != nullptr && m_workspaceGroup->revealActive()) {
      options.require_animation_success = true;
      options.workspace_from = m_workspaceGroup->revealRoot(false);
      options.workspace_to = m_workspaceGroup->revealRoot(true);
    }
  }

  void Output::handleFrame() {
    UMBRIEL_ZONE("Output::handleFrame");
    // A failed DRM commit can immediately queue another frame after logind revokes device access. Stop before that
    // retry loop can keep the final event-loop dispatch alive. A null session belongs to a nested or headless backend
    // and remains renderable.
    if (!outputFrameAllowed(m_server->stopping(), m_server->session())) {
      return;
    }
    if (m_server->m_handoff.connected() && m_server->m_sessionExitRequested) {
      (void)advanceHandoff();
      return;
    }
    if (m_pendingGreeterFrame) {
      return;
    }
    const OutputFrameScope frameScope(*m_server);
    if (m_frameRetryTimer != nullptr) {
      wl_event_source_timer_update(m_frameRetryTimer, 0);
    }
    m_handlingFrame = true;

    flushDirty();
    if (m_hasDeferredMode) {
      m_hasDeferredMode = false;
      applyMode(m_deferredWidth, m_deferredHeight, m_deferredRefresh);
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t nowMsec = static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    // A frame is an effect frame when one was asked for, or when an instance here is eligible or a dynamic input
    // change is pending and the max_fps interval has elapsed (a delay of 1 ms is the helper's "due now"), whichever
    // timeline scheduled the frame. The output's own timer supplies the frames nothing else asks for.
    const bool effectFrame = m_effectFrameDue
        || (!m_server->sessionLocked()
            && (effectEligible() > 0 || audioPending() || liveUniformsPending())
            && effectFrameDelayMs(config().effects.maxFps, nowMsec, m_lastEffectFrameMsec) <= 1);
    m_effectFrameDue = false;
    if (effectFrame) {
      m_lastEffectFrameMsec = nowMsec;
      disarmEffectFrame();
    }
    // Effect time moves only on effect frames, which caps them at max_fps. It follows the clock while nothing here
    // needs frames of its own, so a new instance starts from now, and while the clock is frozen, so the first frozen
    // frame draws the frozen instant.
    const EffectRegistry& effects = m_server->effects();
    bool stampEffectTime =
        effectFrame || (effectEligible() == 0 && (effects.persistentReferenced() || effects.active()));
#ifdef UMBRIEL_HARNESS
    stampEffectTime = stampEffectTime || m_server->animationClockFrozen();
#endif
    if (stampEffectTime) {
      m_effectSeconds = effects.clockSeconds();
    }
    if (effectFrame) {
      m_effectAudio = effects.audio();
      wlr_scene_output_set_effect_audio(m_sceneOutput, m_effectAudio.data());
    }
    // Sample animations on this output's vblank cadence rather than when the frame event got dispatched, so event-loop
    // latency and other outputs' rendering do not make motion steps uneven.
    m_server->tickAnimations(latestVblankMsec());
    if (m_startupFrame.node) {
      if (m_server->loginSession()) {
        // Keep only the public frame behind a managed greeter. A replacement
        // client can take over without leaving the previous prompt on screen.
        auto* blank = m_server->m_lockBlank;
        if (blank->node.enabled && m_startupFrame.node->parent != blank->node.parent) {
          wlr_scene_node_reparent(m_startupFrame.node, blank->node.parent);
          wlr_scene_node_place_above(m_startupFrame.node, &blank->node);
        }
      } else if (std::ranges::any_of(m_server->layerSurfaces(), [this, box = layoutBox()](const auto& layer) {
                   return layer->output() == this && layer->coversBackground(box);
                 })) {
        clearStartupFrame();
      }
    }
    // Live inputs are sampled for the target output's frame, not on the
    // producer's clock. Also push a final unavailable state on disconnect.
    if ((stampEffectTime && m_outputEffectsTimed) || (effectFrame && liveUniformsPending())) {
      applyOutputEffects();
    }

    if (m_workspaceGroup != nullptr) {
      m_workspaceGroup->refreshReveal();
    }
    updateFullscreenStack();
    // Refresh after arrangement and animation so stacking and output transfers are current.
    const auto dimsBehind = [](const auto& rule) { return rule.dimBehind.value_or(0.0) > 0.0; };
    if (std::ranges::any_of(config().windowRules, dimsBehind)) {
      for (const auto& view : m_server->views()) {
        // Each output's frame refreshes only its own views; outputless views have no owner, so every frame takes them.
        if (Output* owner = view->currentOutput(); owner == nullptr || owner == this) {
          view->updateDimBehind();
        }
      }
    }
    const bool dimLayers = std::ranges::any_of(config().layerRules, dimsBehind);
    const bool tickBackdrops = stampEffectTime
        && effects.persistentReferenced()
        && std::ranges::any_of(config().layerRules,
                               [](const LayerRule& rule) { return rule.backdropEffect.has_value(); });
    if (dimLayers || tickBackdrops) {
      for (const auto& layer : m_server->layerSurfaces()) {
        Output* owner = layer->output();
        if (tickBackdrops && owner == this && layer->mapped()) {
          layer->syncBackdrop(false);
        }
        if (dimLayers && (owner == nullptr || owner == this)) {
          layer->updateDimBehind();
        }
      }
    }

    // A direct-scanned fullscreen client may stop submitting as soon as it loses focus. On VRR outputs that can leave
    // the first workspace-switch frame waiting on the old client, so the compositor never gets a vblank to advance the
    // slide. Keep animated outputs on the render path until their final composed frame has settled.
    const bool animationsActive = m_server->animationsActiveFor(this);
    // Persistent effects reading time keep an output drawing on their own timer, never through the animation
    // registry: settle, tearing, and the render lock keep their meanings.
    const bool effectsEligible = !m_server->sessionLocked() && effectEligible() > 0;
    if (animationsActive != m_animationRenderLocked) {
      wlr_output_lock_attach_render(m_output, animationsActive);
      m_animationRenderLocked = animationsActive;
    }

    // Keep preferred color descriptions current as output membership and policy change.
    if (ColorManager* colorManager = m_server->colorManager()) {
      colorManager->updatePreferredDescriptions();
    }

    const int externalLocks = externalRenderLocks();
    View* tearingView = tearingCandidate();
    const bool tearingPolicyRequested = tearingEligible(tearingView);

    bool tearingFrameEligible = tearingPolicyRequested;
    if (!configuredTearingAllowed()) {
      m_tearingFallbackReason.clear();
    } else if (tearingView == nullptr) {
      m_tearingFallbackReason.clear();
    } else if (const std::optional<bool> rule = tearingView->resolvedRules().allowTearing; rule && !*rule) {
      m_tearingFallbackReason.clear();
    } else if (
        !tearingView->resolvedRules().allowTearing && !m_server->surfaceTreeTearingAsync(tearingView->rootSurface())
    ) {
      m_tearingFallbackReason.clear();
    } else if (m_server->sessionLocked()) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "session locked";
    } else if (m_server->overview() != nullptr && m_server->overview()->active()) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "overview active";
    } else if (const char* overlay = m_server->overlays().visibleName(); overlay != nullptr) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = std::format("{} visible", overlay);
    } else if (animationsActive) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "output animation active";
    } else if (m_tearingRecovery.regularCommitPending()) {
      tearingFrameEligible = false;
      m_tearingFallbackReason = "recovering from failed async commit";
    } else {
      m_tearingFallbackReason.clear();
    }
    const bool requestTearing = m_tearingRecovery.requestTearing(tearingFrameEligible);

    if (m_output->width <= 0 || m_output->height <= 0) {
      // Output not configured yet; no clients can be presenting on it either.
      m_handlingFrame = false;
      return;
    }

    // An ordinary frame must dispatch frame callbacks even without damage or after a failed commit:
    // clients can block on wl_surface.frame before submitting their next buffer. Only a deferred
    // cursor update has a guaranteed replacement frame and can postpone these callbacks.
    bool commitFailed = false;
    // Capture may turn a hardware plane transition into real scene damage.
    CursorPlaneState previousPlane;
    const bool cursorMoved = sampleCursorPlaneMotion(previousPlane);
    const bool redraw = wlr_scene_output_needs_redraw(m_sceneOutput);
    const bool sceneChanged = m_output->needs_frame
        || redraw
#ifdef UMBRIEL_HARNESS
        || m_simulatedFrameFailures > 0
#endif
        ;
    if (sceneChanged) {
      // Scene motion under a stationary cursor must reach the client before its next press.
      if (Cursor* cursor = m_server->cursor()) {
        cursor->refreshPointerContents(this);
      }
      // Scrolling or covering a window, unlocking, and powering on can each leave a window that no output draws.
      m_server->armBackgroundFrameTimer();
    }
    // HDR transitions and page-flip-deferred applies both run at the frame boundary
    // after the previous flip has completed.
    const std::optional<bool> deferredApply = m_pageFlipRetry.take();
    const bool frameApplyPending =
        m_hdrTransition.pending(m_output->enabled, hdrRequested()) || deferredApply.has_value();
    if (frameApplyPending) {
      const bool stageGeometry = deferredApply.value_or(false);
      m_inFrame = true;
      bool committed = applyConfiguredState(stageGeometry);
      m_inFrame = false;
#ifdef UMBRIEL_HARNESS
      if (m_simulatedFrameFailures > 0) {
        --m_simulatedFrameFailures;
        committed = false;
        m_output->needs_frame = true;
      }
#endif
      commitFailed = !committed;
      if (committed) {
        if (effectFrame) {
          ++m_effectFrames;
        }
        if (stageGeometry) {
          markDirty(Dirty::LayerArrange | Dirty::Banner);
        }
        m_server->updateOutputManagerConfig();
      }
    }
    // An extra flip just to move the cursor restarts the VRR interval and delays the next game frame.
    // Leave needs_frame set: scene damage schedules its own frame even with a pending cursor update.
    // The frame timer flushes the latest position if the client stalls; any earlier frame cancels it.
    const bool fullscreenVrr =
        m_fullscreenAboveTopLayer && m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    bool deferCursor = false;
    if (cursorMoved
        && fullscreenVrr
        && sceneChanged
        && !redraw
        && !frameApplyPending
        && !m_gammaDirty
        && !m_vrrPending
        && !animationsActive
        && !effectFrame
        && !externalLocks
        && !m_effectCaptureBuilt
        && !requestTearing
        && !m_tearingRecovery.regularCommitPending()
        && m_failedFrameCommits == 0
        && !m_server->sessionLocked()
        && m_frameRetryTimer != nullptr) {
      const int delay = m_vrrCursorPacing.delayMs(nowMsec);
      deferCursor = delay > 0 && wl_event_source_timer_update(m_frameRetryTimer, delay) == 0;
    }
    if (deferCursor) {
      m_lastCursorPlane = previousPlane;
    }
    if (!frameApplyPending && !deferCursor && (sceneChanged || m_gammaDirty || m_vrrPending)) {
      m_inFrame = true;
      if (effectFrame) {
        ++m_effectFrames;
      }
      UMBRIEL_ZONE("Output::render");

      wlr_output_state state{};
      wlr_output_state_init(&state);

      bool commitOk = false;
      const int captureLocks = externalLocks;
      wlr_scene_output_state_options sceneOptions{};
      sceneOptions.defer_scratch_retirement = shouldDeferScratchRetirement();
      sceneOptions.capture_sdr = hdrActive() && captureLocks > 0;
      sceneOptions.effect_capture_pending = effectCapturePending(captureLocks);
      sceneOptions.capture_exclusion = captureExclusionPending(captureLocks);
      m_effectCaptureBuilt = sceneOptions.effect_capture_pending || sceneOptions.capture_exclusion;
      if (sdrGamutStaged(m_sdrGamutTransform != nullptr, configuredSdrGamut(), hdrActive())) {
        sceneOptions.color_transform = m_sdrGamutTransform.get();
      }
      applyWorkspaceReveal(sceneOptions);
      bool built = false;
      {
        UMBRIEL_ZONE("Output::buildState");
        built = wlr_scene_output_build_state(m_sceneOutput, &state, &sceneOptions);
      }
      if (!built && sceneOptions.require_animation_success) {
        // Reject the incomplete frame and resume native slide at the same progress.
        m_workspaceGroup->abandonReveal();
      }
      if (built) {
        // Hardware gamma only (DRM). Nested Wayland has no gamma LUT; leave that alone.
        // Apply only when dirty: uploading the LUT every frame stalls the compositor.
        bool gammaPending = false;
        if (m_gammaDirty) {
          if (hdrActive()) {
            m_gammaDirty = false;
          } else if (wlr_output_get_gamma_size(m_output) > 0) {
            wlr_gamma_control_v1* control =
                wlr_gamma_control_manager_v1_get_control(m_server->gammaManager(), m_output);
            if (!wlr_gamma_control_v1_apply(control, &state)) {
              if (control != nullptr) {
                wlr_gamma_control_v1_send_failed_and_destroy(control);
              }
              m_gammaDirty = false;
            } else {
              gammaPending = true;
            }
          } else {
            m_gammaDirty = false;
          }
        }

        const bool hasBuffer = (state.committed & WLR_OUTPUT_STATE_BUFFER) != 0;
        std::optional<bool> vrrChange;
        if (m_vrrPending && hasBuffer) {
          m_vrrPending = false;
          const bool enabled = configuredVrrEnabled();
          if (m_vrrTransition.shouldTry(enabled, m_output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED)) {
            wlr_output_state_set_adaptive_sync_enabled(&state, enabled);
            if (wlr_output_test_state(m_output, &state)) {
              vrrChange = enabled;
            } else {
              state.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
              m_vrrTransition.reject(enabled);
              kLog.warn(
                  "output '{}': backend rejected {} VRR without a modeset; leaving it {} until the next mode, "
                  "configuration, or HDR change",
                  m_output->name, enabled ? "enabling" : "disabling", enabled ? "off" : "on"
              );
            }
          }
        }
        // Async page flips cannot change VRR_ENABLED.
        bool commitTearing = requestTearing && hasBuffer && !vrrChange;
        const bool recoveringFromFailedCommit = m_tearingRecovery.regularCommitPending();
        bool backendRejectedTearing = false;
        if (commitTearing) {
          state.tearing_page_flip = true;
          if (!wlr_output_test_state(m_output, &state)) {
            state.tearing_page_flip = false;
            commitTearing = false;
            backendRejectedTearing = true;
            m_tearingRecovery.forceRegularCommit();
            m_tearingFallbackReason = "backend rejected async page flip";
          }
        }

        {
          UMBRIEL_ZONE("Output::commitState");
          SceneCommit observation(*this, state);
          commitOk = wlr_output_commit_state(m_output, &state);
        }
#ifdef UMBRIEL_HARNESS
        if (m_simulatedFrameFailures > 0) {
          --m_simulatedFrameFailures;
          commitOk = false;
          m_output->needs_frame = true;
        }
#endif
        if (hasBuffer) {
          m_tearingRecovery.recordCommit(commitTearing, commitOk);
        }
        if (vrrChange) {
          if (commitOk) {
            kLog.info("output '{}': VRR {}", m_output->name, *vrrChange ? "enabled" : "disabled");
            m_server->updateOutputManagerConfig();
          } else {
            m_vrrPending = true;
          }
        }
        if (commitOk && gammaPending) {
          m_gammaDirty = false;
        }
        if (commitOk && hasBuffer) {
          if (fullscreenVrr) {
            m_vrrCursorPacing.committed(redraw, nowMsec);
          } else {
            m_vrrCursorPacing = {};
          }
          m_lastCommitTearing = commitTearing;
          m_trackingPresentation = true;
          m_trackedPresentationCommitSeq = m_output->commit_seq;
          m_lastPresentationPresented.reset();
          m_lastPresentationFlags.reset();
          if (commitTearing) {
            m_tearingFallbackReason.clear();
          } else if (
              recoveringFromFailedCommit && !backendRejectedTearing && !m_tearingRecovery.regularCommitPending()
          ) {
            m_tearingFallbackReason = "recovered with regular page flip";
          }
          if (SessionLock* lock = m_server->sessionLock()) {
            lock->handleOutputCommit(*this, m_output->commit_seq);
          }
        } else if (commitTearing) {
          m_tearingFallbackReason = "async page flip commit failed";
        } else if (hasBuffer && m_tearingRecovery.regularCommitPending()) {
          m_tearingFallbackReason = "regular recovery commit failed";
        }
      }

      wlr_output_state_finish(&state);
      m_inFrame = false;
      commitFailed = !commitOk;
    }

    // Screencopy drops its lock inside the commit; image-copy sessions ask for the release frame when they end.
    if (m_effectCaptureBuilt
        && !(effectCapturePending(externalRenderLocks()) || captureExclusionPending(externalRenderLocks()))) {
      scheduleEffectCaptureRelease();
    }

    // A request_state that arrived mid-commit is applied now that we're out of it.
    if (m_hasDeferredMode) {
      m_hasDeferredMode = false;
      applyMode(m_deferredWidth, m_deferredHeight, m_deferredRefresh);
    }

    if (commitFailed && m_output->idle_frame != nullptr) {
      // Damage, animation, or deferred output work can schedule another idle frame while this frame callback is still
      // running. Remove it before arming the timer, otherwise the idle dispatcher can still recurse without returning
      // to signals.
      wl_event_source_remove(m_output->idle_frame);
      m_output->idle_frame = nullptr;
    }

    if (!commitFailed) {
      m_failedFrameCommits = 0;
      if (m_scratchRetirementPending) {
        armScratchRetirementIdle();
      }
    }

    // A failed commit has no vblank to pace an immediate retry. Defer it so event-loop signal and session sources get
    // dispatched first. This also replaces animation scheduling for the failed frame, otherwise the animation path
    // would recreate the same immediate retry loop.
    switch (outputFrameFollowup(m_server->stopping(), m_server->session(), commitFailed, animationsActive)) {
    case OutputFrameFollowup::Schedule:
      wlr_output_schedule_frame(m_output);
      break;
    case OutputFrameFollowup::RetryDelayed:
      armFrameRetry();
      break;
    case OutputFrameFollowup::None:
      break;
    }

    if ((effectsEligible || audioPending() || liveUniformsPending()) && !commitFailed) {
      armEffectFrame(nowMsec);
    } else {
      disarmEffectFrame();
    }
    m_handlingFrame = false;
    if (deferCursor) {
      return;
    }

    if (Ipc* ipc = m_server->ipc()) {
      ipc->notifyOutputFrame(*this);
    }

    // Never gate this on commit success.
    wlr_scene_output_send_frame_done(m_sceneOutput, &now);
  }

  void Output::handleRequestState(void* data) {
    if (m_server->stopping()) {
      return;
    }
    auto* event = static_cast<wlr_output_event_request_state*>(data);

    // Parent configure can arrive while we are flushing a frame commit. Applying a
    // mode change mid-frame makes the wayland backend reject the primary buffer.
    if (m_inFrame
        && (event->state->committed & WLR_OUTPUT_STATE_MODE) != 0
        && event->state->mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM) {
      m_deferredWidth = event->state->custom_mode.width;
      m_deferredHeight = event->state->custom_mode.height;
      m_deferredRefresh = event->state->custom_mode.refresh;
      m_hasDeferredMode = true;
      return;
    }

    if (!wlr_output_commit_state(m_output, event->state)) {
      wlr_log(WLR_ERROR, "failed to commit requested output state for '%s'", m_output->name);
      return;
    }
    if ((event->state->committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED)) != 0) {
      markDirty(Dirty::LayerArrange | Dirty::Banner | Dirty::Backdrop);
      m_gammaDirty = true;
      m_vrrTransition.reset();
      updateHdrAvailability();
      m_server->updateColorPreferences();
      if (SessionLock* lock = m_server->sessionLock()) {
        lock->handleOutputStateChanged(*this);
      }
      if (m_server->sessionLocked()) {
        m_server->updateLockBlank();
      }
    }
    wlr_output_schedule_frame(m_output);
  }

  bool Output::advanceHandoff() {
    if (!m_output->enabled || wlr_output_is_wl(m_output) || m_handoffPresented.has_value()) {
      return true;
    }
    if (m_handoffCommit || m_output->frame_pending) {
      return false;
    }

    // Never leave a scanned-out client buffer, an effect or a cursor on the final frame.
    if (!m_softwareCursorLocked) {
      wlr_output_lock_software_cursors(m_output, true);
      m_softwareCursorLocked = true;
    }
    wlr_output_state state{};
    wlr_output_state_init(&state);
    bool submitted = false;
    const std::unique_ptr<wlr_texture, decltype(&wlr_texture_destroy)> frame(
        m_server->m_handoff.exitFrame(m_server->renderer(), m_output->name), wlr_texture_destroy
    );
    auto* pass = frame ? wlr_scene_output_begin_final_pass(m_sceneOutput, &state) : nullptr;
    // A failed color pass can still show the public image on SDR. Never send raw SDR pixels to a PQ output.
    const bool drawWallpaper = frame && (pass || !hdrActive());
    if (!pass) {
      pass = wlr_output_begin_render_pass(m_output, &state, nullptr);
    }
    if (pass) {
      const wlr_render_rect_options clear{
          .box = {0, 0, m_output->width, m_output->height},
          .color = {0.0F, 0.0F, 0.0F, 1.0F},
          .clip = nullptr,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      };
      wlr_render_pass_add_rect(pass, &clear);
      if (drawWallpaper) {
        SessionHandoff::draw(pass, frame.get(), *m_output);
      }
      if (wlr_render_pass_submit(pass)) {
        m_handoffCommit = m_output->commit_seq + 1;
        submitted = wlr_output_commit_state(m_output, &state);
      }
    }
    wlr_output_state_finish(&state);
    if (!submitted) {
      m_handoffPresented = false;
    }
    return m_handoffPresented.has_value();
  }

  void Output::finishHandoff() {
    if (!m_output->enabled || wlr_output_is_wl(m_output) || m_handoffPresented.value_or(false)) {
      return;
    }
    // A missed page flip cannot be treated as confirmation that the old desktop is gone.
    kLog.warn("output '{}': could not confirm the handoff frame, disabling output", m_output->name);
    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, false);
    if (!wlr_output_commit_state(m_output, &state)) {
      kLog.error("output '{}': failed to disable output during shutdown", m_output->name);
    }
    wlr_output_state_finish(&state);
  }

  void Output::handlePresent(void* data) {
    const auto* event = static_cast<const wlr_output_event_present*>(data);
    const bool handoff = m_handoffCommit == event->commit_seq;
    if (event->presented && (!m_firstPresented || handoff)) {
      const auto ns = static_cast<int64_t>(event->when.tv_sec) * 1'000'000'000 + event->when.tv_nsec;
      kLog.info(
          "output '{}': {} frame presented at {} ns (commit {})", m_output->name, handoff ? "handoff" : "first", ns,
          event->commit_seq
      );
      m_firstPresented = true;
    }
    if (handoff) {
      m_handoffPresented = event->presented;
    }
    if (m_server->stopping()) {
      return;
    }
#ifdef TRACY_ENABLE
    if (event->presented) {
      if (m_tracyIntervalPlot == nullptr) {
        m_tracyIntervalPlot = tracyPlotName(std::format("{} present interval ms", m_output->name));
        m_tracyVblankPlot = tracyPlotName(std::format("{} vblanks per present", m_output->name));
      }
      const int64_t whenNs = static_cast<int64_t>(event->when.tv_sec) * 1'000'000'000 + event->when.tv_nsec;
      if (m_tracyLastPresentNs != 0) {
        TracyPlot(m_tracyIntervalPlot, static_cast<double>(whenNs - m_tracyLastPresentNs) / 1e6);
      }
      // Above 1 while frames keep coming, the output repeated a vblank: a missed frame.
      if (event->seq != 0 && m_tracyLastPresentSeq != 0) {
        TracyPlot(m_tracyVblankPlot, static_cast<int64_t>(event->seq - m_tracyLastPresentSeq));
      }
      m_tracyLastPresentNs = whenNs;
      m_tracyLastPresentSeq = event->seq;
    }
#endif
    if (event->presented) {
      const bool fixedRefresh =
          event->refresh > 0 && m_output->adaptive_sync_status != WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      m_lastPresentNs = fixedRefresh
          ? static_cast<uint64_t>(event->when.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(event->when.tv_nsec)
          : 0;
      m_refreshNs = fixedRefresh ? static_cast<uint64_t>(event->refresh) : 0;
    }
    if (SessionLock* lock = m_server->sessionLock()) {
      lock->handleOutputPresent(*this, event->commit_seq, event->presented);
    }
    if (!m_trackingPresentation || event->commit_seq != m_trackedPresentationCommitSeq) {
      return;
    }
    m_trackingPresentation = false;
    m_lastPresentationPresented = event->presented;
    if (event->presented) {
      m_vrrCursorPacing.presented(
          static_cast<uint64_t>(event->when.tv_sec) * 1000 + static_cast<uint64_t>(event->when.tv_nsec) / 1'000'000
      );
      m_lastPresentationFlags = event->flags;
    } else {
      m_lastPresentationFlags.reset();
      if (m_lastCommitTearing) {
        m_tearingRecovery.forceRegularCommit();
        m_tearingFallbackReason = "async page flip was not presented";
        wlr_damage_ring_add_whole(&m_sceneOutput->damage_ring);
        if (outputFrameAllowed(m_server->stopping(), m_server->session())) {
          wlr_output_schedule_frame(m_output);
        }
      }
    }
  }

  double Output::latestVblankMsec() const {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t nowNs = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
    const uint64_t vblankNs = latestVblankNs(nowNs, m_lastPresentNs, m_refreshNs);
    const uint64_t sampleNs = vblankNs != 0 ? vblankNs : nowNs;
    return m_server->animationFrameClockMsec(static_cast<double>(sampleNs) / 1e6);
  }

  void Output::handleDestroy() {
    // The backend may still report the output as enabled during its destroy signal.
    m_desktopEnabled = false;
    if (m_output->data == this) {
      m_output->data = nullptr;
    }
    wl_list_remove(&m_frame.link);
    wl_list_remove(&m_requestState.link);
    wl_list_remove(&m_present.link);
    wl_list_remove(&m_destroy.link);
    m_frame.link.next = nullptr;
    m_requestState.link.next = nullptr;
    m_present.link.next = nullptr;
    m_destroy.link.next = nullptr;
    if (m_optimizedBlur != nullptr && m_server->scene() != nullptr) {
      wlr_scene_node_destroy(&m_optimizedBlur->node);
    }
    m_optimizedBlur = nullptr;
    m_server->removeOutput(this);
  }

} // namespace umbriel
