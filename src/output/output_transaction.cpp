#include "output/output_transaction.h"

#include "core/log.h"
#include "output/output.h"

#include <algorithm>
#include <cstdlib>
#include <memory>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    Output* outputOf(const wlr_backend_output_state& state) { return Output::from(DesktopOutput::from(state.output)); }

    bool matchesCurrentBackend(const wlr_output_state& state, const wlr_output& output) {
      if ((state.committed & WLR_OUTPUT_STATE_MODE) != 0) {
        if (state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED) {
          if (state.mode != output.current_mode) {
            return false;
          }
        } else if (
            output.current_mode != nullptr
            || state.custom_mode.width != output.width
            || state.custom_mode.height != output.height
            || state.custom_mode.refresh != output.refresh
        ) {
          return false;
        }
      }
      if ((state.committed & WLR_OUTPUT_STATE_SCALE) != 0
          && wl_fixed_from_double(state.scale) != wl_fixed_from_double(output.scale)) {
        return false;
      }
      if ((state.committed & WLR_OUTPUT_STATE_TRANSFORM) != 0 && state.transform != output.transform) {
        return false;
      }
      const bool adaptiveSyncEnabled = output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
      return (state.committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED) == 0
          || state.adaptive_sync_enabled == adaptiveSyncEnabled;
    }
  } // namespace

  OutputTransaction::Snapshot OutputTransaction::Snapshot::of(wlr_output& output) {
    return {
        .output = &output,
        .enabled = output.enabled,
        .mode = output.current_mode,
        .width = output.width,
        .height = output.height,
        .refresh = output.refresh,
        .scale = output.scale,
        .transform = output.transform,
        .adaptiveSyncSupported = output.adaptive_sync_supported,
        .adaptiveSyncEnabled = output.adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED,
    };
  }

  void OutputTransaction::Snapshot::stage(wlr_output_state& state, bool enable) const {
    wlr_output_state_set_enabled(&state, enable);
    if (!enable) {
      return;
    }
    if (mode != nullptr) {
      wlr_output_state_set_mode(&state, mode);
    } else {
      wlr_output_state_set_custom_mode(&state, width, height, refresh);
    }
    wlr_output_state_set_scale(&state, scale);
    wlr_output_state_set_transform(&state, transform);
    if (adaptiveSyncSupported) {
      wlr_output_state_set_adaptive_sync_enabled(&state, adaptiveSyncEnabled);
    }
  }

  OutputTransaction::OutputTransaction(
      wlr_backend* backend, wlr_output_layout* layout, wlr_output_configuration_v1* request, Policy policy
  )
      : m_backend(backend), m_layout(layout), m_policy(policy) {
    m_states = wlr_output_configuration_v1_build_state(request, &m_stateCount);
    wlr_output_swapchain_manager_init(&m_swapchains, m_backend);
    if (m_states == nullptr || !m_policy.loginSession) {
      return;
    }
    // Keep every head for logical placement, but don't modeset a live display when only its neighbour changed.
    const auto unchanged = std::ranges::partition(states(), [](const auto& state) {
      return state.base.enabled != state.output->enabled
          || (state.base.enabled && !matchesCurrentBackend(state.base, *state.output));
    });
    for (auto& state : unchanged) {
      wlr_output_state_finish(&state.base);
    }
    m_stateCount -= unchanged.size();
  }

  OutputTransaction::~OutputTransaction() {
    if (!m_swapchainsFinished) {
      wlr_output_swapchain_manager_finish(&m_swapchains);
    }
    for (wlr_backend_output_state& state : states()) {
      wlr_output_state_finish(&state.base);
    }
    std::free(m_states);
  }

  bool OutputTransaction::test() {
    return m_states != nullptr
        && keepSleepingOutputsAsleep()
        && (m_stateCount == 0 || wlr_output_swapchain_manager_prepare(&m_swapchains, m_states, m_stateCount));
  }

  bool OutputTransaction::commit() {
    if (!test()) {
      return false;
    }
    for (const wlr_backend_output_state& state : states()) {
      m_snapshots.push_back(Snapshot::of(*state.output));
    }
    if (!buildFrames(m_swapchains, states())) {
      return false;
    }
    m_attempted = true;
    if (m_stateCount == 0 || commitFrames(states())) {
      wlr_output_swapchain_manager_apply(&m_swapchains);
      return true;
    }
    rollBack();
    return false;
  }

  // Output management describes logical desktop membership, while DPMS is physical power. Keep an already sleeping
  // logical output asleep. Its advertised backend properties remain available for complete client transactions, but
  // reject changes that cannot be applied while asleep.
  bool OutputTransaction::keepSleepingOutputsAsleep() {
    bool valid = true;
    for (wlr_backend_output_state& state : states()) {
      const Output* output = outputOf(state);
      if (output == nullptr || !output->desktopEnabled() || !output->dpmsOff() || !state.base.enabled) {
        continue;
      }
      if (!matchesCurrentBackend(state.base, *state.output)) {
        kLog.warn("rejecting output-management property changes for DPMS-off output '{}'", state.output->name);
        valid = false;
        continue;
      }
      wlr_output_state_finish(&state.base);
      wlr_output_state_init(&state.base);
      wlr_output_state_set_enabled(&state.base, false);
    }
    return valid;
  }

  bool
  OutputTransaction::buildFrames(wlr_output_swapchain_manager& manager, std::span<wlr_backend_output_state> states) {
    m_frameMasks.clear();
    for (wlr_backend_output_state& state : states) {
      Output* output = outputOf(state);
      if (output == nullptr) {
        return false;
      }
      const bool enabled =
          (state.base.committed & WLR_OUTPUT_STATE_ENABLED) != 0 ? state.base.enabled : state.output->enabled;
      const bool unbound = wlr_output_layout_get(m_layout, state.output) == nullptr;
      if (enabled && (m_policy.maskFrames || unbound)) {
        m_frameMasks.push_back(output->boundary().mask(state.base));
        if (!m_frameMasks.back()) {
          return false;
        }
      } else if (enabled && m_policy.loginSession) {
        // The first frame at the new scale is rendered before the layout changes.
        output->boundary().placeStartupFrame(&state.base);
      }
      // This frame is built without the reveal pair, so resume native slide first.
      output->abandonReveal();
      // The pending mode, scale or transform may resize the optimized blur cache.
      output->markBlurBackgroundDirty();
      wlr_scene_output_state_options options{};
      options.defer_scratch_retirement = output->scratch().deferred();
      options.swapchain = wlr_output_swapchain_manager_get_swapchain(&manager, state.output);
      // Test frames must carry the same supplied transform as regular frames
      // or the built state silently drops SDR gamut mapping.
      options.color_transform = output->color().sdrTransform();
      if (!wlr_scene_output_build_state(output->sceneOutput(), &state.base, &options)) {
        kLog.error("failed to build output-management scene state for '{}'", state.output->name);
        return false;
      }
    }
    return true;
  }

  bool OutputTransaction::commitFrames(std::span<wlr_backend_output_state> states) {
    std::vector<std::unique_ptr<ScanoutObserver::SceneCommit>> observations;
    observations.reserve(states.size());
    for (const wlr_backend_output_state& state : states) {
      if (Output* output = outputOf(state)) {
        observations.push_back(std::make_unique<ScanoutObserver::SceneCommit>(output->scanout(), state.base));
      }
    }
    // Each output's successful commit event is authoritative even if a later child backend fails the group.
    return commitToBackend(states);
  }

  bool OutputTransaction::commitToBackend(std::span<wlr_backend_output_state> states) {
#ifdef UMBRIEL_HARNESS
    // As when one of several GPUs refuses its share: the outputs of the others have changed by then.
    const auto refused = std::ranges::find_if(states, [](const wlr_backend_output_state& state) {
      return outputOf(state)->takeRefusalForTest();
    });
    if (refused != states.end()) {
      std::ranges::rotate(refused, std::next(refused), states.end());
      (void)wlr_backend_commit(m_backend, states.data(), states.size() - 1);
      return false;
    }
#endif
    return wlr_backend_commit(m_backend, states.data(), states.size());
  }

  bool OutputTransaction::commitAlone(std::span<wlr_backend_output_state> states) {
    wlr_output_swapchain_manager manager{};
    wlr_output_swapchain_manager_init(&manager, m_backend);
    const bool committed = wlr_output_swapchain_manager_prepare(&manager, states.data(), states.size())
        && buildFrames(manager, states)
        && commitFrames(states);
    if (committed) {
      wlr_output_swapchain_manager_apply(&manager);
    }
    wlr_output_swapchain_manager_finish(&manager);
    return committed;
  }

  void OutputTransaction::rollBack() {
    // Release the failed frames first: restoring may need their buffers.
    wlr_output_swapchain_manager_finish(&m_swapchains);
    m_swapchainsFinished = true;
    for (wlr_backend_output_state& state : states()) {
      wlr_output_state_finish(&state.base);
      wlr_output_state_init(&state.base);
    }

    std::vector<wlr_backend_output_state> previous(m_snapshots.size());
    for (size_t i = 0; i < m_snapshots.size(); ++i) {
      previous[i].output = m_snapshots[i].output;
      wlr_output_state_init(&previous[i].base);
      m_snapshots[i].stage(previous[i].base, m_snapshots[i].enabled);
    }
    const bool restoredAsGroup = commitAlone(previous);
    // Release any buffers built from the grouped rollback swapchains before trying a one-output recovery path.
    for (wlr_backend_output_state& state : previous) {
      wlr_output_state_finish(&state.base);
    }

    bool restored = true;
    for (const Snapshot& snapshot : m_snapshots) {
      if (!snapshot.enabled && !restoreDormant(snapshot)) {
        restored = false;
      }
    }
    if (!restoredAsGroup) {
      for (const Snapshot& snapshot : m_snapshots) {
        if (snapshot.enabled && !restoreEnabled(snapshot)) {
          restored = false;
        }
      }
    }

    if (!restored) {
      kLog.error("failed to restore all outputs after a partial output-management commit");
    } else if (!restoredAsGroup) {
      kLog.warn("restored a partial output-management commit one output at a time");
    }
  }

  bool OutputTransaction::restoreEnabled(const Snapshot& snapshot) {
    wlr_backend_output_state state{};
    state.output = snapshot.output;
    wlr_output_state_init(&state.base);
    snapshot.stage(state.base, true);
    const bool restored = commitAlone({&state, 1});
    wlr_output_state_finish(&state.base);
    return restored;
  }

  // A successful child-backend commit can change the remembered mode of an output which was disabled before the
  // transaction. Restore each such head alone and disable it immediately, avoiding resource pressure from temporarily
  // enabling several dormant heads at once.
  bool OutputTransaction::restoreDormant(const Snapshot& snapshot) {
    wlr_output_state expected{};
    wlr_output_state_init(&expected);
    snapshot.stage(expected, true);
    bool restored = (snapshot.mode == nullptr && (snapshot.width <= 0 || snapshot.height <= 0))
        || matchesCurrentBackend(expected, *snapshot.output)
        || restoreEnabled(snapshot);
    wlr_output_state_finish(&expected);

    if (snapshot.output->enabled) {
      wlr_output_state disabled{};
      wlr_output_state_init(&disabled);
      wlr_output_state_set_enabled(&disabled, false);
      restored = wlr_output_commit_state(snapshot.output, &disabled) && restored;
      wlr_output_state_finish(&disabled);
    }
    return restored;
  }

} // namespace umbriel
