#include "server/config_reload.h"

#include "config/config.h"
#include "core/log.h"
#include "focus/focus_manager.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/gestures.h"
#include "input/keyboards.h"
#include "input/pointer_devices.h"
#include "input/seat.h"
#include "input/tablet_devices.h"
#include "input/touch_devices.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "output/output.h"
#include "output/output_topology.h"
#include "overview/overview.h"
#include "scene/background_effect.h"
#include "scene/effect_registry.h"
#include "scene/output_effects.h"
#include "view/effect_selections.h"
#include "view/popup.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <string>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  void applyConfiguredBlur(wlr_scene* scene) {
    const AppearanceConfig::Blur& blur = config().appearance.blur;
    wlr_scene_set_blur_data(
        scene, blur.passes, blur.radius, static_cast<float>(blur.noise), static_cast<float>(blur.brightness),
        static_cast<float>(blur.contrast), static_cast<float>(blur.saturation)
    );
  }

  ConfigReload::ConfigReload(
      Desktop desktop, FocusManager& focus, OutputTopology& outputs, Input input, Rendering rendering, Hooks hooks
  )
      : m_desktop(desktop), m_focus(focus), m_outputs(outputs), m_input(input), m_rendering(std::move(rendering)),
        m_hooks(std::move(hooks)) {}

  bool ConfigReload::previewOutputs() {
    m_desktop.overview.forceClose();
    return applyEffects(
        {.outputState = true, .tearingPolicy = true, .directScanoutPolicy = true}, OutputState::Previewed
    );
  }

  void ConfigReload::acceptPreview(ConfigReloadResult result) {
    if (std::exchange(result.effects.outputState, false)) {
      m_outputs.clearEnableOverrides();
    }
    apply(result);
  }

  void ConfigReload::apply(const ConfigReloadResult& result) {
    if (result.success) {
      const ConfigChange& change = result.change;
      m_hooks.cancelPreview();
      const bool systemKeymapChanged = m_input.keyboards.refreshSystemKeymap();
      // Reconfiguring the registry cancels pending shortcut reviews. Keep them alive through cosmetic reloads.
      if (change.globalShortcuts
          || change.keybinds
          || change.general
          || change.input
          || change.securityContextRules
          || systemKeymapChanged) {
        m_hooks.shortcutsChanged();
      }
      if (change.drm) {
        kLog.warn("DRM configuration changed; restart Umbriel to apply it");
      }
      if (change.keybinds) {
        m_input.bindings.reload();
      }
      if (change.scratchpads) {
        m_desktop.scratchpads.reconcileConfig();
      }
      if (result.effects.invalidatesOverview()) {
        // A four-finger gesture must not reopen a presentation this close invalidates.
        m_input.gestures.cancelForLayoutChange();
        m_desktop.overview.forceClose();
      }
      applyEffects(result.effects, OutputState::Configured);
      applyRenderer(change);
#if UMBRIEL_HAS_XWAYLAND
      if (change.general) {
        m_hooks.generalChanged();
      }
#endif
      if (systemKeymapChanged && !result.effects.input) {
        m_input.keyboards.applyConfig();
      }
      if (change.colors || change.appearance) {
        m_hooks.themeChanged();
      }
      const std::string changed = change.summary();
      const std::string effects = result.effects.summary();
      kLog.info(
          "config reloaded (sections: {}; effects: {})", changed.empty() ? "none" : changed,
          effects.empty() ? "none" : effects
      );
    }
    m_hooks.loadEnded();
    m_hooks.chromeStale(Dirty::Cheatsheet);
  }

  bool ConfigReload::applyEffects(const ConfigEffects& effects, OutputState state) {
    if (!effects.any()) {
      return true;
    }
    if (effects.workspaceLayout || effects.workspaceInventory || effects.outputState) {
      endLayoutInteractions();
    }
    applyEffectPresets(effects);
    if (effects.sceneBlur) {
      applyBlur();
    }
    if (effects.input) {
      applyInput();
    }
    if (effects.internalUi) {
      m_hooks.chromeStale(Dirty::Cheatsheet);
    }
    const bool applied = applyOutputs(effects, state);
    applyWorkspaces(effects);
    if (effects.viewChrome) {
      applyViewChrome();
    } else if (effects.effects) {
      for (View* view : m_rendering.selections.sortedViews()) {
        view->ruleEffects().apply();
      }
    }
    applyScratchpads(effects);
    if (effects.layerEffects) {
      applyLayerSurfaces();
    }
    if (effects.dialogAttachment) {
      reconcileDialogs();
    }
    return applied;
  }

  // Settles every interaction whose meaning depends on the workspace axis or the layout objects about to be replaced,
  // while those still exist.
  void ConfigReload::endLayoutInteractions() {
    m_input.cursor.grab().cancelLayoutInteraction();
    m_input.gestures.cancelForLayoutChange();
    for (const auto& output : m_outputs.all()) {
      if (WorkspaceGroup* group = m_desktop.workspaces.groupOn(output.get())) {
        group->slide().finish();
      }
    }
  }

  void ConfigReload::applyEffectPresets(const ConfigEffects& effects) {
    if (effects.effects) {
      m_rendering.selections.reconcile();
    }
    if (effects.animation || effects.effects) {
      m_rendering.effects.prepare(m_rendering.renderer());
    }
    if (effects.effects) {
      // The next frame re-arms the effect timer from the new max_fps.
      for (const auto& output : m_outputs.all()) {
        if (output->effects().eligible() > 0) {
          output->effects().requestFrame();
        }
      }
    }
  }

  void ConfigReload::applyBlur() {
    applyConfiguredBlur(m_rendering.scene);
    m_rendering.backgroundEffect.setBlurAvailable(config().clientBlurAvailable());
    for (const auto& output : m_outputs.all()) {
      output->markDirty(Dirty::LayerArrange);
    }
  }

  void ConfigReload::applyInput() {
    m_focus.cancelHoverRaise();
    m_input.keyboards.applyConfig();
    m_input.pointers.applyConfig();
    m_input.tablets.applyConfig();
    m_input.touch.applyConfig();
    m_input.seat.applyConfig();
    m_input.cursor.applyConfig();
    for (const auto& output : m_outputs.all()) {
      output->cursorPlane().applyConfig();
    }
  }

  bool ConfigReload::applyOutputs(const ConfigEffects& effects, OutputState state) {
    bool applied = true;
    if (effects.outputState) {
      // A successful output-policy reload is the explicit boundary for temporary output-management choices, including
      // overrides retained for a currently disconnected monitor.
      if (state == OutputState::Configured) {
        m_outputs.clearEnableOverrides();
      }
      applied = m_outputs.applyConfig();
    }
    if (effects.tearingPolicy) {
      for (const auto& output : m_outputs.all()) {
        output->presentation().resetTearing();
      }
    }
    if (effects.directScanoutPolicy) {
      for (const auto& output : m_outputs.all()) {
        output->applyDirectScanoutConfig();
      }
    }
    return applied;
  }

  void ConfigReload::applyWorkspaces(const ConfigEffects& effects) {
    if (effects.workspaceInventory) {
      for (const auto& output : m_outputs.all()) {
        if (WorkspaceGroup* group = m_desktop.workspaces.groupOn(output.get())) {
          group->reconcileInventory();
        }
      }
      // Reaches the workspaces parked without an output too.
      m_desktop.workspaces.reconcileDeclared();
    }
    if (effects.workspaceLayout) {
      for (const auto& output : m_outputs.all()) {
        if (WorkspaceGroup* group = m_desktop.workspaces.groupOn(output.get())) {
          group->refreshLayouts();
        }
      }
      m_input.cursor.grab().cancelStaleTiledResize();
      // Privacy also applies to detached workspaces and to dialogs outside their layout membership.
      for (const auto& view : m_desktop.views.all()) {
        view->refreshCaptureProtection();
      }
    }
  }

  void ConfigReload::applyViewChrome() {
    for (View* view : m_rendering.selections.sortedViews()) {
      view->refreshConfigChrome();
    }
    // An open menu never commits again, so a blur change would otherwise wait for its next frame.
    Popup::refreshAllBlur();
    // Screen and cursor presets take their palette from [colors] too.
    m_rendering.effects.applyOutputEffects();
    m_hooks.backdropChanged();
  }

  void ConfigReload::applyScratchpads(const ConfigEffects& effects) {
    if (effects.animation) {
      m_desktop.scratchpads.applyConfig();
    }
    // Scratchpad workspaces are in no output's inventory, so applyWorkspaces() does not reach them.
    if (effects.workspaceLayout) {
      m_desktop.scratchpads.refreshLayouts();
    }
  }

  void ConfigReload::applyLayerSurfaces() {
    for (const auto& layer : m_desktop.layers.all()) {
      if (layer->mapped()) {
        layer->applyConfig();
      }
    }
  }

  void ConfigReload::reconcileDialogs() {
    // Focus moves promote views in the registry, so walk a snapshot.
    std::vector<View*> views;
    views.reserve(m_desktop.views.all().size());
    for (const auto& view : m_desktop.views.all()) {
      views.push_back(view.get());
    }
    for (View* view : views) {
      if (view->mapped()) {
        view->attachment().reconcile();
      }
    }
  }

  void ConfigReload::applyRenderer(const ConfigChange& change) {
    if (change.general) {
      fx_renderer_set_nvidia_sync_workaround(m_rendering.renderer(), config().general.nvidiaSyncWorkaround);
    }
    if (change.appearance) {
      fx_renderer_set_corner_shape(
          m_rendering.renderer(),
          config().appearance.cornerShape == CornerShape::Circular ? FX_CORNER_SHAPE_CIRCULAR : FX_CORNER_SHAPE_SMOOTH
      );
      for (const auto& output : m_outputs.all()) {
        output->scheduleFullFrame();
      }
    }
  }

} // namespace umbriel
