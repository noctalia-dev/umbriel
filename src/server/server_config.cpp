#include "config/config_watcher.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/background_effect.h"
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
      m_outputEnableOverrides.clear();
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
      m_cursor->cancelLayoutInteraction();
      m_gestures->cancelForLayoutChange();
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->slideFinish();
        }
      }
    }
    if (effects.effects) {
      reconcileEffectSelections();
    }
    if (effects.animation || effects.effects) {
      effectRegistry().prepare(m_renderer);
    }
    if (effects.effects) {
      // The next frame re-arms the effect timer from the new max_fps.
      for (const auto& output : m_outputs) {
        if (output->effectEligible() > 0) {
          output->scheduleEffectFrame();
        }
      }
    }

    if (effects.sceneBlur) {
      const Config::Appearance::Blur& blur = config().appearance.blur;
      wlr_scene_set_blur_data(
          m_scene, blur.passes, blur.radius, static_cast<float>(blur.noise), static_cast<float>(blur.brightness),
          static_cast<float>(blur.contrast), static_cast<float>(blur.saturation)
      );
      m_backgroundEffect->setBlurAvailable(config().clientBlurAvailable());
      for (const auto& output : m_outputs) {
        output->markDirty(Dirty::LayerArrange);
      }
    }
    if (effects.input) {
      m_focus.cancelHoverRaise();
      m_keyboards->applyConfig();
      m_pointers->applyConfig();
      m_tabletDevices->applyConfig();
      m_touchDevices->applyConfig();
      m_seat->applyConfig();
      m_cursor->applyConfig();
      for (const auto& output : m_outputs) {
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
        m_outputEnableOverrides.clear();
      }
      m_deferOutputManagerConfig = true;
      for (const auto& output : m_outputs) {
        if (!output->applyOutputState()) {
          applied = false;
        }
      }
      m_deferOutputManagerConfig = false;
      for (const auto& output : m_outputs) {
        if (output->desktopEnabled()) {
          continue;
        }
        Output* fallback = nullptr;
        for (const auto& candidate : m_outputs) {
          if (candidate.get() != output.get() && candidate->desktopEnabled() && candidate->wlr()->enabled) {
            fallback = candidate.get();
            break;
          }
        }
        reassignOutputViews(output.get(), fallback);
      }
      scheduleDisplacedViewRestore();
      updateOutputManagerConfig();
      // A disabled output must not keep keyboard focus: pull it onto a live one.
      m_focus.refocus();
    }
    if (effects.surfaceScalePolicy || effects.outputState) {
      // Scale may have changed; every surface must hear about it or scale-aware
      // clients keep mapping input with the stale scale.
      refreshSurfaceScales();
    }
    if (effects.surfaceScalePolicy) {
      // A client may keep its existing buffer when the sampling policy changes.
      for (const auto& output : m_outputs) {
        output->scheduleFullFrame();
      }
    }
    if (effects.tearingPolicy) {
      for (const auto& output : m_outputs) {
        output->resetTearingState();
      }
    }
    if (effects.directScanoutPolicy) {
      for (const auto& output : m_outputs) {
        output->applyDirectScanoutConfig();
      }
    }
    if (effects.workspaceInventory) {
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->reconcileInventory();
        }
      }
      reconcileDeclaredWorkspaces();
    }
    if (effects.workspaceLayout) {
      for (const auto& output : m_outputs) {
        if (WorkspaceGroup* group = output->workspaceGroup()) {
          group->refreshLayouts();
        }
      }
      m_cursor->cancelStaleTiledResize();
      // Privacy also applies to detached workspaces and to dialogs outside their layout membership.
      for (const auto& view : views()) {
        if (view != nullptr) {
          view->refreshCaptureProtection();
        }
      }
    }
    if (effects.viewChrome) {
      for (View* view : sortedEffectViews()) {
        view->refreshConfigChrome();
      }
      // An open menu never commits again, so a blur change would otherwise wait for its next frame.
      Popup::refreshAllBlur();
      // Screen and cursor presets take their palette from [colors] too.
      m_effects.applyOutputEffects();
      markDirty(Dirty::Backdrop);
      if (m_sessionLocked) {
        updateLockBlank();
      }
    }
    if (effects.effects && !effects.viewChrome) {
      for (View* view : sortedEffectViews()) {
        view->applyDynamicRules();
      }
    }
    if (effects.animation && m_scratchpadManager != nullptr) {
      m_scratchpadManager->applyConfig();
    }
    // Scratchpad workspaces are in no output's inventory, so the refreshLayouts pass above does not reach them.
    if ((effects.workspaceLayout || effects.viewChrome) && m_scratchpadManager != nullptr) {
      m_scratchpadManager->refreshLayouts();
    }
    if (effects.layerEffects) {
      for (const auto& layer : m_layerSurfaces) {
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
        m_ipc->cancelOutputPreview();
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
        m_bindCooldowns.clear();
        m_pendingReleases.reconcileReleaseBinds(config().keybinds);
      }
      if (result.change.scratchpads && m_scratchpadManager != nullptr) {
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
        for (const auto& output : m_outputs) {
          output->scheduleFullFrame();
        }
      }
      if (systemKeymapChanged && !result.effects.input) {
        m_keyboards->applyConfig();
      }
      if ((result.change.colors || result.change.appearance) && m_ipc != nullptr) {
        m_ipc->notifyThemeChanged();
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
