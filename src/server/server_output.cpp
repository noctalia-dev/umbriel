#include "config/config.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/pointer_warp_protocol.h"
#include "input/seat.h"
#include "input/toplevel_drag.h"
#include "layer/layer_surface.h"
#include "lock/session_lock.h"
#include "output/color_manager.h"
#include "output/desktop_frame.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/close_snapshots.h"
#include "scene/effect_registry.h"
#include "scene/scene_context.h"
#include "scene/screenshot_selection.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/capture_scale_protocol.h"
#include "server/drm_lease.h"
#include "server/ipc.h"
#include "server/output_region_capture_protocol.h"
#include "server/permissions.h"
#include "server/renderer_recovery.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"
#if UMBRIEL_HAS_XWAYLAND
#include "xwayland/xwayland.h"
#endif

#include <memory>
#include <string>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  void Server::onNewOutput(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newOutput);
    auto* output = static_cast<wlr_output*>(data);
    if (output->non_desktop) {
      if (self->m_drmLeaseManager == nullptr || !self->m_drmLeaseManager->offerOutput(output)) {
        kLog.warn("non-desktop output {} is unavailable for DRM leasing", output->name);
      }
      return;
    }
    self->m_outputs->add(output);
  }

  void Server::outputStateChanged(DesktopOutput& output) {
    if (m_sessionState.hidden()) {
      m_lock->updateBlank();
    }
    if (SessionLock* lock = m_lock->session()) {
      lock->handleOutputStateChanged(output);
    }
  }

  std::unique_ptr<Output> Server::createOutput(wlr_output* output) {
    return std::make_unique<Output>(
        sceneContext(), sessionContext(), *m_desktopFrame,
        OutputBackend{
            .device = m_renderDevice,
            .session = m_session,
            .handoff = m_runtime.handoff(),
            .connectorHdr = m_outputs->connectorHdrState(),
            .colorManager = *m_colorManager,
            .surfaceColors = m_surfaceColors,
            .gamma = m_gammaManager,
            .tearing = m_tearingControlManager,
        },
        OutputHooks{
            .stateChanged = [this](DesktopOutput& changed) { outputStateChanged(changed); },
            .advertisedChanged = [this] { m_outputs->publish(); },
            .committed =
                [this](DesktopOutput& committed, uint32_t commitSeq) {
                  if (SessionLock* lock = m_lock->session()) {
                    lock->handleOutputCommit(committed, commitSeq);
                  }
                },
            .presented =
                [this](DesktopOutput& shown, uint32_t commitSeq, bool presented) {
                  if (SessionLock* lock = m_lock->session()) {
                    lock->handleOutputPresent(shown, commitSeq, presented);
                  }
                },
            .sceneChanging =
                [this](DesktopOutput& drawn) {
                  // Scene motion under a stationary cursor must reach the client before its next press.
                  m_cursor->refreshPointerContents(&drawn);
                  // Scrolling or covering a window, unlocking, and powering on can each leave a window that no output
                  // draws.
                  m_clientFrames->arm();
                },
            .frameHandled =
                [this](const Output& handled) {
                  if (m_ipc != nullptr) {
                    m_ipc->frameWaits().outputDrew(handled);
                  }
                },
            .destroyed = [this](Output& gone) { m_outputs->remove(gone); },
            .rebuildRenderer = [this] { m_rendererRecovery->rebuild(); },
            .cursorRecorded = [this](const wlr_output* recorded) { return m_captureSessions->readsCursor(recorded); },
            .visibleOverlay = [this] { return m_overlays->visibleName(); },
            .lockBlank = [this] { return m_lock->blank(); },
            .handingOver = [this] { return m_runtime.handoff().connected() && m_runtime.exitRequested(); },
        },
        output
    );
  }

  OutputTopology::Hooks Server::outputTopologyHooks() {
    return {
        .create = [this](wlr_output* output) { return createOutput(output); },
        .started =
            [this](Output& output) {
              m_effectSelections.resolveOutput(output);
              output.effects().apply();
              m_workspaceInventory->addGroup(output);
            },
        .endInteractions =
            [this] {
              m_cursor->grab().cancelLayoutInteraction();
              m_gestures->cancelForLayoutChange();
            },
        .leaving =
            [this](Output& output) {
              m_screenshotSelection->cancel();
              if (m_ipc != nullptr) {
                m_ipc->liveInputs().forget(output);
              }
              m_overview->onOutputRemoved(&output);
              m_gestures->cancelForOutput(&output);
              if (!m_cursor->grab().isPassthrough()) {
                m_cursor->grab().reset();
              }
              m_cursor->grab().forgetOutput(output);
            },
        .evacuated =
            [this](Output& output) {
              if (SessionLock* lock = m_lock->session()) {
                lock->forgetOutput(output.wlr());
              }
            },
        .membershipChanged =
            [this] {
              m_chrome->markDirty(Dirty::Backdrop | Dirty::Banner | Dirty::Cheatsheet | Dirty::QuitConfirm);
              if (m_sessionState.hidden()) {
                m_lock->updateBlank();
                m_sceneRoots->raiseLock();
              }
              if (SessionLock* lock = m_lock->session()) {
                lock->outputsChanged();
              }
              m_colorManager->updatePreferredDescriptions();
            },
        .layoutChanged =
            [this] {
              m_screenshotSelection->cancel();
              m_chrome->markDirty(Dirty::Backdrop);
              m_cursor->handleOutputLayoutChange();
#if UMBRIEL_HAS_XWAYLAND
              if (m_xwayland != nullptr) {
                m_xwayland->handleOutputLayoutChange();
              }
              m_eisInput->updateOutputs();
#endif
              m_inputCapture->updateOutputs();
            },
        .published =
            [this] {
              m_inputCapture->updateOutputs();
              m_idleInhibitors->refresh();
            },
        .preview =
            {
                .apply = [this] { return m_configReload->previewOutputs(); },
                .accept = [this](const ConfigReloadResult& result) { m_configReload->acceptPreview(result); },
            },
    };
  }

  void Server::onSetGamma(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_setGamma);
    auto* event = static_cast<wlr_gamma_control_manager_v1_set_gamma_event*>(data);
    if (Output* out = Output::from(DesktopOutput::from(event->output))) {
      out->color().gammaChanged(event->control);
    }
  }

  // `effects.screen_cast` follows the sessions on an output source; only that output rebinds.
  void Server::refreshScreenCast(wlr_output* captured) {
    DesktopOutput* output = DesktopOutput::from(captured);
    if (output == nullptr) {
      return;
    }
    const std::string before(output->effects().screenSlot().effectiveName());
    m_effectSelections.resolveOutput(*output);
    if (output->effects().screenSlot().effectiveName() != before) {
      kLog.debug(
          "{} screen effect '{}' -> '{}'", captured->name, before, output->effects().screenSlot().effectiveName()
      );
      output->effects().apply();
    }
  }

} // namespace umbriel
