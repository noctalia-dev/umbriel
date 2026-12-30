#include "output/desktop_frame.h"

#include "config/config.h"
#include "core/log.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "core/tracy.h"
#include "focus/focus_manager.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "layer/material/shell_material.h"
#include "output/layer_arrangement.h"
#include "overview/overview.h"
#include "scene/desktop_chrome.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cmath>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");
  } // namespace

  DesktopFrame::DesktopFrame(
      const SessionContext& session, const Desktop& desktop, ShellMaterial& material, FocusManager& focus,
      const EffectRegistry& effects, DesktopChrome& chrome
  )
      : m_session(session), m_desktop(desktop), m_content(desktop, session.seat), m_material(material), m_focus(focus),
        m_effects(effects), m_chrome(chrome) {}

  void DesktopFrame::flush(DesktopOutput& output) {
    UMBRIEL_ZONE("Output::flushDirty");
    Dirty pending = output.takeDirty();
    // Order matters: exclusive zones define the usable area, the layout fills
    // it, and the chrome sits over the result.
    if (has(pending, Dirty::LayerArrange)) {
      output.arrangeLayers();
      // Changing the usable area makes the layout stale, so arrangeLayers marks it, after this set was taken. Take
      // again rather than let that wait a frame; the same holds for anything a later step records for a step further
      // down.
      pending |= output.takeDirty();
    }
    if (has(pending, Dirty::LayerArrange | Dirty::ShellMaterial)) {
      m_material.update(output.sceneOutput(), output.layerTrees());
    }
    if (WorkspaceGroup* group = has(pending, Dirty::Layout) ? m_content.workspaces(output) : nullptr) {
      group->flushArrange();
    }
    // Server-wide chrome is flushed by whichever output frames first; each step is idempotent and cheap.
    m_chrome.flush(pending);
  }

  void DesktopFrame::arrangeLayers(DesktopOutput& output) {
    const wlr_output& live = *output.wlr();
    wlr_box outputArea{};
    wlr_output_effective_resolution(output.wlr(), &outputArea.width, &outputArea.height);
    if (outputArea.width <= 0 || outputArea.height <= 0) {
      output.forgetUsableArea();
      return;
    }

    int physicalWidth = 0;
    int physicalHeight = 0;
    wlr_output_transformed_resolution(output.wlr(), &physicalWidth, &physicalHeight);
    // All anchors must reach the same perimeter as shell materials at fractional scales (layout/struts).
    const wlr_box layerArea = {
        .x = 0,
        .y = 0,
        .width = static_cast<int>(std::ceil(static_cast<double>(physicalWidth) / live.scale)),
        .height = static_cast<int>(std::ceil(static_cast<double>(physicalHeight) / live.scale)),
    };
    wlr_box usable = arrangeLayerSurfaces(output.layerTrees(), layerArea);
    // Apply only the reservations, not the extra layer coverage, to the window layout.
    usable.width = std::max(0, usable.width - (layerArea.width - outputArea.width));
    usable.height = std::max(0, usable.height - (layerArea.height - outputArea.height));
    // A decorative frame constrains windows, not the shell's own panels or input shields.
    m_material.reserve(output.layerTrees(), outputArea, usable);

    const bool usableAreaChanged = output.adoptArrangement(layerArea, outputArea, usable);
    m_desktop.scratchpads.refreshOutputGeometry(&output);

    m_session.events.changed(StateEvent::Layers);
    // A workspace arrange is unanimated, so running it for a layer that reserves nothing (an OSD) would land an
    // in-flight scroll at once.
    if (!usableAreaChanged) {
      return;
    }
    const wlr_box area = output.usableArea();
    m_session.events.changed(StateEvent::Outputs);
    output.markDirty(Dirty::QuitConfirm);
    kLog.debug("{} usable={}x{}+{}+{}", live.name, area.width, area.height, area.x, area.y);
    if (WorkspaceGroup* group = m_content.workspaces(output); group != nullptr && group->active() != nullptr) {
      group->active()->markArrange(false);
    }
  }

  void DesktopFrame::refresh(DesktopOutput& output, bool effectsStamped) {
    if (WorkspaceGroup* group = m_content.workspaces(output)) {
      group->slide().refreshReveal();
    }
    stackFullscreen(output);
    refreshDimming(output, effectsStamped);
  }

  // Only a fullscreen box spanning the output lifts the fullscreen root above the shell's top layers. An unrevealed
  // tiled fullscreen view stays in its column, so it must not cover the panels.
  bool DesktopFrame::fullscreenCovers(const DesktopOutput& output) const {
    const WorkspaceGroup* group = m_content.workspaces(output);
    const Workspace* workspace = group != nullptr ? group->active() : nullptr;
    const wlr_box box = output.layoutBox();
    return workspace != nullptr
        && box.width > 0
        && box.height > 0
        && std::ranges::any_of(workspace->allViews(), [&box](const View* view) {
             const wlr_fbox fullscreen = view->motion().presentedBox();
             return view->mapped()
                 && (view->role().scheduledFullscreen() || view->role().currentFullscreen())
                 && view->presented()
                 && fullscreen.x <= box.x
                 && fullscreen.y <= box.y
                 && fullscreen.x + fullscreen.width >= box.x + box.width
                 && fullscreen.y + fullscreen.height >= box.y + box.height;
           });
  }

  void DesktopFrame::stackFullscreen(DesktopOutput& output) {
    if (m_session.state.hidden() || m_desktop.overview.active()) {
      return;
    }
    if (output.stackFullscreen(fullscreenCovers(output))) {
      m_focus.refreshLayerFocus(&output);
    }
    m_desktop.scratchpads.updateStacking();
  }

  void DesktopFrame::topLayerSettled(DesktopOutput& output) { m_focus.refreshLayerFocus(&output); }

  // Runs after arrangement and animation, so stacking and output transfers are current.
  void DesktopFrame::refreshDimming(const DesktopOutput& output, bool effectsStamped) const {
    const auto dimsBehind = [](const auto& rule) { return rule.dimBehind.value_or(0.0) > 0.0; };
    // Each output's frame refreshes only its own content; what is on no output has no owner, so every frame takes it.
    const auto refreshedHere = [&output](const DesktopOutput* owner) { return owner == nullptr || owner == &output; };
    if (std::ranges::any_of(config().windowRules, dimsBehind)) {
      for (const auto& view : m_desktop.views.all()) {
        if (refreshedHere(view->currentOutput())) {
          view->opacity().updateDimBehind();
        }
      }
    }
    const bool dimLayers = std::ranges::any_of(config().layerRules, dimsBehind);
    const bool tickBackdrops = effectsStamped
        && m_effects.persistentReferenced()
        && std::ranges::any_of(config().layerRules,
                               [](const LayerRule& rule) { return rule.backdropEffect.has_value(); });
    if (!dimLayers && !tickBackdrops) {
      return;
    }
    for (const auto& layer : m_desktop.layers.all()) {
      const DesktopOutput* owner = layer->output();
      if (tickBackdrops && owner == &output && layer->mapped()) {
        layer->syncBackdrop(false);
      }
      if (dimLayers && refreshedHere(owner)) {
        layer->updateDimBehind();
      }
    }
  }

  void DesktopFrame::stageReveal(const DesktopOutput& output, wlr_scene_output_state_options& options) const {
    if (const WorkspaceGroup* group = m_content.workspaces(output); group != nullptr && group->slide().revealing()) {
      options.require_animation_success = true;
      options.workspace_from = group->slide().revealRoot(false);
      options.workspace_to = group->slide().revealRoot(true);
    }
  }

  void DesktopFrame::abandonReveal(const DesktopOutput& output) const {
    if (WorkspaceGroup* group = m_content.workspaces(output)) {
      group->slide().abandonReveal();
    }
  }

} // namespace umbriel
