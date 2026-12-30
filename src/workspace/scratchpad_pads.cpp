#include "workspace/scratchpad_pads.h"

#include "config/config.h"
#include "config/resolve_layout.h"
#include "config/store.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad_roster.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  const ScratchpadConfig* scratchpadDefinition(std::string_view name) {
    const auto definition = std::ranges::find(config().scratchpads, name, &ScratchpadConfig::name);
    return definition != config().scratchpads.end() ? &*definition : nullptr;
  }

  bool scratchpadAnimationsEnabled() { return config().animation.enabled && config().animation.scratchpad.enabled; }

  namespace {
    bool isModal(const Scratchpad& pad) {
      const ScratchpadConfig* definition = scratchpadDefinition(pad.name);
      return definition == nullptr || definition->modal;
    }
  } // namespace

  bool Scratchpad::presents(const View* view) const {
    // A dialog shows with the window it belongs to.
    return visible && output != nullptr && (solo == nullptr || openedFrom(view, solo));
  }

  double Scratchpad::shown() const { return std::clamp(fade.current(), 0.0, 1.0); }

  ScratchpadPads::ScratchpadPads(SceneContext scene, const ScratchpadRoster& roster)
      : m_scene(scene), m_roster(roster), m_backdrop(scene) {}

  ScratchpadPads::~ScratchpadPads() = default;

  void ScratchpadPads::add(const std::set<std::string, std::less<>>& names) {
    for (const std::string& name : names) {
      m_pads[name].name = name;
    }
  }

  Scratchpad* ScratchpadPads::find(std::string_view name) {
    const auto pad = m_pads.find(name);
    return pad != m_pads.end() ? &pad->second : nullptr;
  }

  const Scratchpad* ScratchpadPads::find(std::string_view name) const {
    const auto pad = m_pads.find(name);
    return pad != m_pads.end() ? &pad->second : nullptr;
  }

  const Scratchpad* ScratchpadPads::shownOn(const DesktopOutput* output) const {
    const auto shown = std::ranges::find_if(m_pads, [output](const auto& entry) {
      return output != nullptr && entry.second.visible && entry.second.output == output;
    });
    return shown != m_pads.end() ? &shown->second : nullptr;
  }

  Scratchpad* ScratchpadPads::shownOn(const DesktopOutput* output) {
    const Scratchpad* pad = std::as_const(*this).shownOn(output);
    return pad != nullptr ? find(pad->name) : nullptr;
  }

  Workspace* ScratchpadPads::workspaceOf(std::string_view name) const {
    const Scratchpad* pad = find(name);
    return pad != nullptr ? pad->workspace.get() : nullptr;
  }

  Workspace* ScratchpadPads::visibleWorkspaceOn(const DesktopOutput* output) const {
    const Scratchpad* pad = shownOn(output);
    return pad != nullptr ? pad->workspace.get() : nullptr;
  }

  std::vector<Workspace*> ScratchpadPads::workspaces() const {
    std::vector<Workspace*> workspaces;
    for (const auto& [name, pad] : m_pads) {
      if (pad.workspace != nullptr) {
        workspaces.push_back(pad.workspace.get());
      }
    }
    return workspaces;
  }

  void ScratchpadPads::refreshLayouts() {
    for (auto& [name, pad] : m_pads) {
      Workspace* workspace = pad.workspace.get();
      if (workspace == nullptr) {
        continue;
      }
      // A config reload reasserts the configured mode, dropping any runtime workspace-set-layout override.
      workspace->clearLayoutModeOverride();
      ResolvedLayoutConfig layout = resolveScratchpadLayout(config(), name);
      if (workspace->layoutConfig() != layout) {
        workspace->applyLayoutConfig(std::move(layout));
      } else {
        workspace->tabs().sync();
      }
    }
  }

  DesktopOutput* ScratchpadPads::presentationOutput(std::string_view name, DesktopOutput* fallback) const {
    const Scratchpad* pad = find(name);
    return pad != nullptr && pad->visible && pad->output != nullptr ? pad->output : fallback;
  }

  std::string_view ScratchpadPads::launchDestination(std::string_view name) const {
    const ScratchpadConfig* definition = name.empty() ? nullptr : scratchpadDefinition(name);
    return definition == nullptr || definition->captureLaunches ? name : std::string_view{};
  }

  std::string_view ScratchpadPads::activeOn(const DesktopOutput* output) const {
    const Scratchpad* pad = shownOn(output);
    return pad != nullptr && pad->active ? std::string_view(pad->name) : std::string_view{};
  }

  void ScratchpadPads::deactivateOn(const DesktopOutput* output) {
    for (auto& [name, pad] : m_pads) {
      if (pad.output == output) {
        pad.active = false;
      }
    }
  }

  bool ScratchpadPads::modalOn(const DesktopOutput* output) const {
    const Scratchpad* pad = shownOn(output);
    return pad != nullptr && isModal(*pad);
  }

  bool ScratchpadPads::stickyOn(const DesktopOutput* output) const {
    const Scratchpad* pad = shownOn(output);
    const ScratchpadConfig* definition = pad != nullptr ? scratchpadDefinition(pad->name) : nullptr;
    return definition != nullptr && definition->sticky;
  }

  float ScratchpadPads::fadeFor(const Workspace* workspace) const {
    const auto entry = std::ranges::find_if(m_pads, [workspace](const auto& candidate) {
      return workspace != nullptr && candidate.second.workspace.get() == workspace;
    });
    return entry != m_pads.end() ? static_cast<float>(entry->second.shown()) : 0.0F;
  }

  void ScratchpadPads::retargetFade(Scratchpad& pad, bool animateTransition) {
    // A pad with no output draws nowhere, so its fade holds no state worth animating.
    const double target = pad.visible && pad.output != nullptr ? 1.0 : 0.0;
    if (animateTransition && scratchpadAnimationsEnabled() && (pad.fade.animating() || pad.fade.current() != target)) {
      const auto& animation = config().animation.scratchpad;
      pad.fade.retarget(target, animation.durationMs, animation.curve);
    } else {
      pad.fade.snap(target);
    }
    updateBackdrop(pad.output);
    // Retargeting keeps the current alpha, so an empty pad may produce no scene damage to start its fade.
    if (pad.output != nullptr && pad.fade.animating()) {
      wlr_output_schedule_frame(pad.output->wlr());
    }
  }

  bool ScratchpadPads::tick(double nowMsec) {
    bool moved = false;
    for (auto& [name, pad] : m_pads) {
      if (pad.fade.tick(nowMsec)) {
        moved = true;
        updateBackdrop(pad.output);
        // The dim and blur node carry one fade, so its shader follows the pad that owns the alpha, never the pad that
        // happened to tick: a non-modal pad has no backdrop even while it animates.
        if (const Scratchpad* owner = backdropOwner(pad.output)) {
          m_backdrop.bindEffect(*pad.output, owner->fade);
        }
      }
      // A pad workspace's closing snapshots follow that pad's own visibility fade, so opening another pad on the same
      // output cannot revive them. This also reaps snapshots dropped with an output.
      if (pad.workspace != nullptr) {
        pad.workspace->snapshots().sync();
      }
    }
    return moved;
  }

  bool ScratchpadPads::animating() const {
    return std::ranges::any_of(m_pads, [](const auto& entry) { return entry.second.fade.animating(); });
  }

  bool ScratchpadPads::animatingOn(const DesktopOutput* output) const {
    return std::ranges::any_of(m_pads, [output](const auto& entry) {
      return entry.second.output == output && entry.second.fade.animating();
    });
  }

  const Scratchpad* ScratchpadPads::backdropOwner(const DesktopOutput* output) const {
    // Only a modal pad draws a backdrop, and each pad carries its own fade: a modal pad fading out keeps dimming behind
    // whatever else is shown, instead of handing the output's backdrop to a pad that has none.
    const Scratchpad* owner = nullptr;
    for (const auto& [name, pad] : m_pads) {
      if (output != nullptr
          && pad.output == output
          && isModal(pad)
          && (owner == nullptr || pad.shown() > owner->shown())) {
        owner = &pad;
      }
    }
    return owner;
  }

  void ScratchpadPads::updateBackdrop(DesktopOutput* output) {
    if (output != nullptr) {
      const Scratchpad* owner = backdropOwner(output);
      m_backdrop.update(*output, owner != nullptr ? static_cast<float>(owner->shown()) : 0.0F);
    }
  }

  void ScratchpadPads::updateStacking(const std::function<bool(const DesktopOutput*)>& windowsFading) const {
    bool anyOverFullscreen = false;
    for (DesktopOutput* output : m_scene.outputs.all()) {
      const bool fading = animatingOn(output) || windowsFading(output);
      bool topLayerOverScratchpad = false;
      for (const auto& [name, pad] : m_pads) {
        // A pad fading out stays lifted until it is gone, so it does not drop under the fullscreen window.
        if (pad.output != output || (!pad.visible && !fading)) {
          continue;
        }
        bool holdsFullscreen = false;
        bool presentsFullscreen = false;
        for (const View* view : m_roster.windows(name)) {
          if (view->role().scheduledFullscreen() || view->role().currentFullscreen()) {
            holdsFullscreen = true;
            presentsFullscreen = presentsFullscreen || pad.presents(view);
          }
        }
        if (output->fullscreenAboveTopLayer() || holdsFullscreen) {
          anyOverFullscreen = true;
        }
        if (pad.visible && output->fullscreenAboveTopLayer() && !presentsFullscreen) {
          topLayerOverScratchpad = true;
        }
      }
      output->setTopLayerAboveScratchpad(topLayerOverScratchpad);
    }
    m_scene.roots.placeScratchpads(anyOverFullscreen);
  }

} // namespace umbriel
