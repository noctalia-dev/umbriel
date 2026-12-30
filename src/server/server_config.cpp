#include "config/config_watcher.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/background_effect.h"
#include "server/ipc.h"
#include "server/keyboards.h"
#include "server/pointer_devices.h"
#include "server/server.h"
#include "server/tablet_devices.h"
#include "server/touch_devices.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "xwayland/xwayland.h"

#include <string>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

  } // namespace

  bool Server::applyOutputPreview() {
    m_overview->forceClose();
    return applyConfig({.outputState = true, .tearingPolicy = true, .directScanoutPolicy = true}, true);
  }

  void Server::acceptOutputPreview(ConfigReloadResult result) {
    // The preview has already committed the display modes. Apply the remaining reload effects once.
    if (result.effects.outputState) {
      m_outputs.clearEnableOverrides();
      result.effects.outputState = false;
    }
    handleConfigReload(result);
  }

  bool Server::applyConfig(const ConfigEffects& effects, bool preview) {
    if (!effects.any()) {
      return true;
    }
    bool applied = true;
    // Settle every interaction whose meaning depends on the workspace axis or the
    // layout objects about to be replaced, while those still exist.
    if (effects.workspaceLayout || effects.workspaceInventory || effects.outputState) {
      m_cursor->grab().cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      for (const DesktopOutput* output : m_desktopOutputs.all()) {
        if (WorkspaceGroup* group = m_workspaceInventory.groupOn(output)) {
          group->slideFinish();
        }
      }
    }
    if (effects.effects) {
      m_effectSelections.reconcile();
    }
    if (effects.animation || effects.effects) {
      m_effects.prepare(m_renderer);
    }
    if (effects.effects) {
      // The next frame re-arms the effect timer from the new max_fps.
      for (const auto& output : m_outputs.all()) {
        if (output->effectEligible() > 0) {
          output->scheduleEffectFrame();
        }
      }
    }

    if (effects.sceneBlur) {
      const AppearanceConfig::Blur& blur = config().appearance.blur;
      wlr_scene_set_blur_data(
          m_scene, blur.passes, blur.radius, static_cast<float>(blur.noise), static_cast<float>(blur.brightness),
          static_cast<float>(blur.contrast), static_cast<float>(blur.saturation)
      );
      m_backgroundEffect->setBlurAvailable(config().clientBlurAvailable());
      for (const auto& output : m_outputs.all()) {
        output->markDirty(Dirty::LayerArrange);
      }
    }
    if (effects.input) {
      m_focus->cancelHoverRaise();
      m_keyboards->applyConfig();
      m_pointers->applyConfig();
      m_tabletDevices->applyConfig();
      m_touchDevices->applyConfig();
      m_seat->applyConfig();
      m_cursor->applyConfig();
      for (const auto& output : m_outputs.all()) {
        output->applyCursorConfig();
      }
    }
    if (effects.internalUi) {
      markDirty(Dirty::Cheatsheet);
    }
    if (effects.outputState) {
      // A successful output-policy reload is the explicit boundary for
      // temporary output-management choices, including overrides retained for
      // a currently disconnected monitor.
      if (!preview) {
        m_outputs.clearEnableOverrides();
      }
      applied = m_outputs.applyConfig();
    }
    if (effects.tearingPolicy) {
      for (const auto& output : m_outputs.all()) {
        output->resetTearingState();
      }
    }
    if (effects.directScanoutPolicy) {
      for (const auto& output : m_outputs.all()) {
        output->applyDirectScanoutConfig();
      }
    }
    if (effects.workspaceInventory) {
      for (const DesktopOutput* output : m_desktopOutputs.all()) {
        if (WorkspaceGroup* group = m_workspaceInventory.groupOn(output)) {
          group->reconcileInventory();
        }
      }
      m_workspaceInventory.reconcileDeclared();
    }
    if (effects.workspaceLayout) {
      for (const DesktopOutput* output : m_desktopOutputs.all()) {
        if (WorkspaceGroup* group = m_workspaceInventory.groupOn(output)) {
          group->refreshLayouts();
        }
      }
      m_cursor->grab().cancelStaleTiledResize();
      // Privacy also applies to detached workspaces and to dialogs outside their layout membership.
      for (const auto& view : views()) {
        if (view != nullptr) {
          view->refreshCaptureProtection();
        }
      }
    }
    if (effects.viewChrome) {
      for (View* view : m_effectSelections.sortedViews()) {
        view->refreshConfigChrome();
      }
      // An open menu never commits again, so a blur change would otherwise wait for its next frame.
      Popup::refreshAllBlur();
      // Screen and cursor presets take their palette from [colors] too.
      m_effects.applyOutputEffects();
      markDirty(Dirty::Backdrop);
      if (m_sessionState.hidden()) {
        m_lock.updateBlank();
      }
    }
    if (effects.effects && !effects.viewChrome) {
      for (View* view : m_effectSelections.sortedViews()) {
        view->applyDynamicRules();
      }
    }
    if (effects.animation && m_scratchpadManager.alive()) {
      m_scratchpadManager->applyConfig();
    }
    // Scratchpad workspaces are in no output's inventory, so the refreshLayouts pass above does not reach them.
    if (effects.workspaceLayout && m_scratchpadManager.alive()) {
      m_scratchpadManager->refreshLayouts();
    }
    if (effects.layerEffects) {
      for (const auto& layer : m_layers.all()) {
        if (layer->mapped()) {
          layer->applyConfig();
        }
      }
    }
    if (effects.dialogAttachment) {
      // Focus moves promote views in the registry, so walk a snapshot.
      std::vector<View*> views;
      views.reserve(m_registry.all().size());
      for (const auto& view : m_registry.all()) {
        views.push_back(view.get());
      }
      for (View* view : views) {
        if (view->mapped()) {
          view->reconcileAttachment();
        }
      }
    }
    return applied;
  }

  void Server::handleConfigReload(const ConfigReloadResult& result) {
    if (result.success) {
      if (m_ipc) {
        m_ipc->outputPreview().cancel();
      }
      const bool systemKeymapChanged = m_keyboards->refreshSystemKeymap();
      // Reconfiguring the registry cancels pending shortcut reviews. Keep them alive through cosmetic reloads.
      if (m_globalShortcuts != nullptr
          && (result.change.globalShortcuts
              || result.change.keybinds
              || result.change.general
              || result.change.input
              || result.change.securityContextRules
              || systemKeymapChanged)) {
        m_globalShortcuts->refreshConfig();
      }
      if (result.change.drm) {
        kLog.warn("DRM configuration changed; restart Umbriel to apply it");
      }
      if (result.change.keybinds) {
        m_bindings.reload();
      }
      if (result.change.scratchpads && m_scratchpadManager.alive()) {
        m_scratchpadManager->reconcileConfig();
      }
      if (result.effects.invalidatesOverview()) {
        // A four-finger gesture must not reopen a presentation this close invalidates.
        m_gestures->cancelForLayoutChange();
        m_overview->forceClose();
      }
      applyConfig(result.effects);
      if (result.change.general) {
        fx_renderer_set_nvidia_sync_workaround(m_renderer, config().general.nvidiaSyncWorkaround);
        if (m_xwayland != nullptr) {
          m_xwayland->updatePrimaryOutput();
        }
      }
      if (result.change.appearance) {
        fx_renderer_set_corner_shape(
            m_renderer,
            config().appearance.cornerShape == CornerShape::Circular ? FX_CORNER_SHAPE_CIRCULAR : FX_CORNER_SHAPE_SMOOTH
        );
        for (const auto& output : m_outputs.all()) {
          output->scheduleFullFrame();
        }
      }
      if (systemKeymapChanged && !result.effects.input) {
        m_keyboards->applyConfig();
      }
      if ((result.change.colors || result.change.appearance) && m_ipc != nullptr) {
        m_ipc->events().changed(IpcEvent::Theme);
      }
      const std::string changed = result.change.summary();
      const std::string effects = result.effects.summary();
      kLog.info(
          "config reloaded (sections: {}; effects: {})", changed.empty() ? "none" : changed,
          effects.empty() ? "none" : effects
      );
    }
    showConfigDiagnostics();
    markDirty(Dirty::Cheatsheet);
    if (m_configWatcher != nullptr) {
      m_configWatcher->watch(configWatchPaths());
    }
  }

} // namespace umbriel
