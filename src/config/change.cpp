#include "config/change.h"

#include "config/effect_actions.h"
#include "core/output_identity.h"

#include <algorithm>
#include <string_view>

namespace umbriel {
  namespace {

    const OutputRule* findOutputRule(const Config& config, const std::string& name) {
      const auto rule = std::ranges::find_if(config.outputs, [&](const OutputRule& candidate) {
        return outputNamesEqual(candidate.name, name);
      });
      return rule != config.outputs.end() ? &*rule : nullptr;
    }

    bool outputRuleNamesChanged(const Config& before, const Config& after) {
      if (before.outputs.size() != after.outputs.size()) {
        return true;
      }
      return std::ranges::any_of(before.outputs, [&](const OutputRule& rule) {
        return findOutputRule(after, rule.name) == nullptr;
      });
    }

    template <typename Equal> bool outputProjectionChanged(const Config& before, const Config& after, Equal equal) {
      for (const OutputRule& rule : before.outputs) {
        if (!equal(&rule, findOutputRule(after, rule.name))) {
          return true;
        }
      }
      for (const OutputRule& rule : after.outputs) {
        if (findOutputRule(before, rule.name) == nullptr && !equal(nullptr, &rule)) {
          return true;
        }
      }
      return false;
    }

    bool sameOutputState(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.enabled == rhs.enabled
          && lhs.mode == rhs.mode
          && lhs.position == rhs.position
          && lhs.scale == rhs.scale
          && lhs.transform == rhs.transform
          && lhs.vrr == rhs.vrr
          && lhs.hdr == rhs.hdr
          && lhs.sdrWhite == rhs.sdrWhite
          && lhs.sdrTransfer == rhs.sdrTransfer
          && lhs.colorProfile == rhs.colorProfile
          && lhs.colorProfileMtime == rhs.colorProfileMtime
          && lhs.sdrGamut == rhs.sdrGamut
          && lhs.bitDepth == rhs.bitDepth;
    }

    bool sameOutputTearingPolicy(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.allowTearing == rhs.allowTearing;
    }

    bool sameOutputScreenEffect(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.screenEffect == rhs.screenEffect && lhs.screenCastEffect == rhs.screenCastEffect;
    }

    bool selectsScreenEffect(const Config& settings) {
      return std::ranges::any_of(settings.outputs, [](const OutputRule& rule) {
        return rule.screenEffect.has_value() || rule.screenCastEffect.has_value();
      });
    }

    bool sameAnimationEffects(const AnimationConfig& before, const AnimationConfig& after) {
      // Overview is the last event.
      for (unsigned slot = 0; slot <= static_cast<unsigned>(AnimationEvent::Overview); ++slot) {
        const auto event = static_cast<AnimationEvent>(slot);
        const std::string* lhs = before.eventEffect(event).effect;
        if (lhs != nullptr && *lhs != *after.eventEffect(event).effect) {
          return false;
        }
      }
      return before.windowsDrag == after.windowsDrag
          && before.windowsResize.enabled == after.windowsResize.enabled
          && before.windowsResize.physics == after.windowsResize.physics;
    }

    bool selectsEffect(const std::vector<WindowRule>& rules) {
      return std::ranges::any_of(rules, [](const WindowRule& rule) {
        return rule.borderEffect.has_value()
            || rule.windowEffect.has_value()
            || rule.backdropEffect.has_value()
            || rule.animationWindowsInEffect.has_value()
            || rule.animationWindowsOutEffect.has_value()
            || rule.animationWindowsMoveEffect.has_value()
            || rule.animationBorderEffect.has_value()
            || rule.animationDimUnfocusedEffect.has_value();
      });
    }

    // A rule that enables or restyles an animation changes which shared programs are needed, so the registry
    // re-prepares. Pinned by ruleAnimationStyleOrEnablementChangeRepreparesAnimations.
    bool affectsAnimationPrograms(const std::vector<WindowRule>& rules) {
      return std::ranges::any_of(rules, [](const WindowRule& rule) {
        return rule.animationWindowsInEnabled.has_value()
            || rule.animationWindowsOutEnabled.has_value()
            || rule.animationWindowsMoveEnabled.has_value()
            || rule.animationWindowsResizeEnabled.has_value()
            || rule.animationBorderEnabled.has_value()
            || rule.animationDimUnfocusedEnabled.has_value()
            || rule.animationWindowsInStyle.has_value()
            || rule.animationWindowsOutStyle.has_value();
      });
    }

    bool decidesAttachment(const std::vector<WindowRule>& rules) {
      return std::ranges::any_of(rules, [](const WindowRule& rule) { return rule.attachToParent.has_value(); });
    }

    bool sameOutputDirectScanoutPolicy(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.directScanout == rhs.directScanout;
    }

    bool sameOutputLayout(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.layout == rhs.layout && lhs.workspaceAxis == rhs.workspaceAxis;
    }

    bool sameWindowTearingPolicy(const Config& before, const Config& after) {
      size_t beforeIndex = 0;
      size_t afterIndex = 0;
      while (true) {
        while (beforeIndex < before.windowRules.size() && !before.windowRules[beforeIndex].allowTearing.has_value()) {
          ++beforeIndex;
        }
        while (afterIndex < after.windowRules.size() && !after.windowRules[afterIndex].allowTearing.has_value()) {
          ++afterIndex;
        }
        const bool beforeEnd = beforeIndex == before.windowRules.size();
        const bool afterEnd = afterIndex == after.windowRules.size();
        if (beforeEnd || afterEnd) {
          return beforeEnd && afterEnd;
        }

        const WindowRule& lhs = before.windowRules[beforeIndex++];
        const WindowRule& rhs = after.windowRules[afterIndex++];
        if (lhs.appIdPatterns != rhs.appIdPatterns
            || lhs.titlePatterns != rhs.titlePatterns
            || lhs.initialTitlePatterns != rhs.initialTitlePatterns
            || lhs.xdgTagPatterns != rhs.xdgTagPatterns
            || lhs.outputPatterns != rhs.outputPatterns
            || lhs.matchWorkspace != rhs.matchWorkspace
            || lhs.sandboxEnginePatterns != rhs.sandboxEnginePatterns
            || lhs.matchContentType != rhs.matchContentType
            || lhs.matchFocused != rhs.matchFocused
            || lhs.matchFloating != rhs.matchFloating
            || lhs.matchFullscreen != rhs.matchFullscreen
            || lhs.matchMaximized != rhs.matchMaximized
            || lhs.matchMaximizedToEdges != rhs.matchMaximizedToEdges
            || lhs.matchPinned != rhs.matchPinned
            || lhs.matchScratchpad != rhs.matchScratchpad
            || lhs.matchAlone != rhs.matchAlone
            || lhs.matchLayouts != rhs.matchLayouts
            || lhs.matchOnlyWindow != rhs.matchOnlyWindow
            || lhs.matchDialog != rhs.matchDialog
            || lhs.matchCastTarget != rhs.matchCastTarget
            || lhs.matchAtStartup != rhs.matchAtStartup
            || lhs.allowTearing != rhs.allowTearing) {
          return false;
        }
      }
    }

    bool sameWorkspaceInventory(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.workspaces == rhs.workspaces && lhs.minWorkspaces == rhs.minWorkspaces;
    }

    // Title bar actions are read when a gesture runs one, so changing them redraws and rearranges nothing.
    AppearanceConfig withoutTitleBarActions(AppearanceConfig appearance) {
      appearance.titleBar.actions = {};
      return appearance;
    }

    bool sameWorkspaceDeclarations(const Config& before, const Config& after) {
      size_t beforeIndex = 0;
      size_t afterIndex = 0;
      while (true) {
        while (beforeIndex < before.workspaceRules.size() && before.workspaceRules[beforeIndex].index) {
          ++beforeIndex;
        }
        while (afterIndex < after.workspaceRules.size() && after.workspaceRules[afterIndex].index) {
          ++afterIndex;
        }
        const bool beforeEnd = beforeIndex == before.workspaceRules.size();
        const bool afterEnd = afterIndex == after.workspaceRules.size();
        if (beforeEnd || afterEnd) {
          return beforeEnd && afterEnd;
        }

        const WorkspaceConfig& lhs = before.workspaceRules[beforeIndex++];
        const WorkspaceConfig& rhs = after.workspaceRules[afterIndex++];
        if (lhs.name != rhs.name
            || !outputNamesEqual(lhs.homeOutput, rhs.homeOutput)
            || lhs.persistent != rhs.persistent
            || lhs.order != rhs.order) {
          return false;
        }
      }
    }

  } // namespace

  std::vector<std::string> configuredEffectActionRoots(const Config& config) {
    std::vector<std::string> roots;
    const auto add = [&roots](const Keybind& bind) {
      if (const auto reference = effectActionReference(bind)) {
        roots.emplace_back(reference->name);
      }
    };
    for (const auto& bind : config.keybinds) {
      add(bind);
    }
    for (const auto& corner : config.hotCorners.corners) {
      if (corner.enabled && corner.action) {
        add(*corner.action);
      }
    }
    for (const auto& edge : config.hotEdges.edges) {
      if (edge.enabled && edge.action) {
        add(*edge.action);
      }
    }
    const auto& titleBarActions = config.appearance.titleBar.actions;
    for (const auto* action :
         {&titleBarActions.doubleClick, &titleBarActions.middleClick, &titleBarActions.rightClick,
          &titleBarActions.scrollUp, &titleBarActions.scrollDown}) {
      if (*action) {
        add(**action);
      }
    }
    std::ranges::sort(roots);
    roots.erase(std::ranges::unique(roots).begin(), roots.end());
    return roots;
  }

  ConfigEffects ConfigEffects::between(const Config& before, const Config& after) {
    // A new descriptor rule can override an existing connector rule for a live
    // output. Without runtime identities here, a name-set change must
    // conservatively refresh every output projection.
    const bool outputNamesChanged = outputRuleNamesChanged(before, after);
    const bool outputState = outputNamesChanged || outputProjectionChanged(before, after, sameOutputState);
    const bool tearingPolicy = outputNamesChanged
        || outputProjectionChanged(before, after, sameOutputTearingPolicy)
        || !sameWindowTearingPolicy(before, after);
    const bool directScanoutPolicy =
        outputNamesChanged || outputProjectionChanged(before, after, sameOutputDirectScanoutPolicy);
    const bool workspaceInventory = outputNamesChanged
        || outputProjectionChanged(before, after, sameWorkspaceInventory)
        || before.workspaces.emptyAbove != after.workspaces.emptyAbove
        || !sameWorkspaceDeclarations(before, after);
    const bool outputLayout = outputNamesChanged || outputProjectionChanged(before, after, sameOutputLayout);
    const AppearanceConfig beforeAppearance = withoutTitleBarActions(before.appearance);
    const AppearanceConfig afterAppearance = withoutTitleBarActions(after.appearance);
    const bool sceneBlur = before.appearance.blur != after.appearance.blur
        || before.optimizedBlurNeeded() != after.optimizedBlurNeeded()
        || before.clientBlurAvailable() != after.clientBlurAvailable();
    const bool focusAppearance = before.animation.enabled != after.animation.enabled
        || before.animation.dimUnfocused != after.animation.dimUnfocused
        || before.animation.windowsOpacity != after.animation.windowsOpacity;
    const auto hasBackdrop = [](const LayerRule& rule) { return rule.backdropEffect.has_value(); };
    const bool layerBackdrop =
        std::ranges::any_of(before.layerRules, hasBackdrop) || std::ranges::any_of(after.layerRules, hasBackdrop);
    const bool effectsChanged = before.effects != after.effects
        || (layerBackdrop && before.layerRules != after.layerRules)
        || configuredEffectActionRoots(before) != configuredEffectActionRoots(after)
        || (outputNamesChanged && (selectsScreenEffect(before) || selectsScreenEffect(after)))
        || outputProjectionChanged(before, after, sameOutputScreenEffect)
        || !sameAnimationEffects(before.animation, after.animation)
        || before.input.dwellClick.indicator.enabled != after.input.dwellClick.indicator.enabled
        || (before.windowRules != after.windowRules
            && (selectsEffect(before.windowRules)
                || selectsEffect(after.windowRules)
                || affectsAnimationPrograms(before.windowRules)
                || affectsAnimationPrograms(after.windowRules)));
    return {
        .outputState = outputState,
        .tearingPolicy = tearingPolicy,
        .directScanoutPolicy = directScanoutPolicy,
        .workspaceInventory = workspaceInventory,
        .workspaceLayout = workspaceInventory
            || outputLayout
            || before.layout != after.layout
            || before.workspaceRules != after.workspaceRules
            || before.appearance.totalBorderWidth() != after.appearance.totalBorderWidth()
            || before.appearance.tabBar != after.appearance.tabBar
            || beforeAppearance.titleBar != afterAppearance.titleBar,
        .sceneBlur = sceneBlur,
        // [colors] owns the border, backdrop, insert-hint, and shadow colors, so
        // any color edit refreshes window chrome.
        .viewChrome = beforeAppearance != afterAppearance
            || before.colors != after.colors
            || before.windowRules != after.windowRules
            || focusAppearance,
        .layerEffects = sceneBlur
            || (layerBackdrop && (effectsChanged || before.colors != after.colors))
            || before.appearance.shadow != after.appearance.shadow
            || before.colors.shadow != after.colors.shadow
            || before.layerRules != after.layerRules,
        .animation = before.animation != after.animation,
        .input =
            before.input != after.input || before.hotCorners != after.hotCorners || before.hotEdges != after.hotEdges,
        .overviewPresentation = before.overview != after.overview || before.colors != after.colors,
        .internalUi = before.colors != after.colors || before.general.modKey != after.general.modKey,
        .effects = effectsChanged,
        .dialogAttachment = before.general.attachModalDialogs != after.general.attachModalDialogs
            || (before.windowRules != after.windowRules
                && (decidesAttachment(before.windowRules) || decidesAttachment(after.windowRules))),
    };
  }

  ConfigEffects ConfigEffects::everything() {
    return {
        .outputState = true,
        .tearingPolicy = true,
        .directScanoutPolicy = true,
        .workspaceInventory = true,
        .workspaceLayout = true,
        .sceneBlur = true,
        .viewChrome = true,
        .layerEffects = true,
        .animation = true,
        .input = true,
        .overviewPresentation = true,
        .internalUi = true,
        .effects = true,
        .dialogAttachment = true,
    };
  }

  ConfigChange ConfigChange::everything() {
    return {
        .colors = true,
        .appearance = true,
        .animation = true,
        .overview = true,
        .hotCorners = true,
        .hotEdges = true,
        .layout = true,
        .workspaces = true,
        .general = true,
        .drm = true,
        .environment = true,
        .events = true,
        .input = true,
        .keybinds = true,
        .globalShortcuts = true,
        .outputs = true,
        .windowRules = true,
        .layerRules = true,
        .securityContextRules = true,
        .scratchpads = true,
        .workspaceRules = true,
        .effects = true,
    };
  }

  ConfigChange ConfigChange::between(const Config& before, const Config& after) {
    return {
        .colors = before.colors != after.colors,
        .appearance = before.appearance != after.appearance,
        .animation = before.animation != after.animation,
        .overview = before.overview != after.overview,
        .hotCorners = before.hotCorners != after.hotCorners,
        .hotEdges = before.hotEdges != after.hotEdges,
        .layout = before.layout != after.layout,
        .workspaces = before.workspaces != after.workspaces,
        .general = before.general != after.general,
        .drm = before.drm != after.drm,
        .environment = before.environment != after.environment,
        .events = before.events != after.events,
        .input = before.input != after.input,
        .keybinds = before.keybinds != after.keybinds,
        .globalShortcuts = before.globalShortcuts != after.globalShortcuts,
        .outputs = before.outputs != after.outputs,
        .windowRules = before.windowRules != after.windowRules,
        .layerRules = before.layerRules != after.layerRules,
        .securityContextRules = before.securityContextRules != after.securityContextRules,
        .scratchpads = before.scratchpads != after.scratchpads,
        .workspaceRules = before.workspaceRules != after.workspaceRules,
        .effects = before.effects != after.effects,
    };
  }

  std::string ConfigChange::summary() const {
    std::string out;
    const auto add = [&out](bool changed, std::string_view name) {
      if (!changed) {
        return;
      }
      if (!out.empty()) {
        out += ", ";
      }
      out += name;
    };
    add(colors, "colors");
    add(appearance, "appearance");
    add(animation, "animation");
    add(overview, "overview");
    add(hotCorners, "hot corners");
    add(hotEdges, "hot edges");
    add(layout, "layout");
    add(workspaces, "workspaces");
    add(general, "general");
    add(drm, "drm");
    add(environment, "environment");
    add(events, "events");
    add(input, "input");
    add(keybinds, "keybinds");
    add(globalShortcuts, "global shortcuts");
    add(outputs, "outputs");
    add(windowRules, "window rules");
    add(layerRules, "layer rules");
    add(securityContextRules, "security context rules");
    add(scratchpads, "scratchpads");
    add(workspaceRules, "workspace rules");
    add(effects, "effects");
    return out;
  }

  std::string ConfigEffects::summary() const {
    std::string out;
    const auto add = [&out](bool changed, std::string_view name) {
      if (!changed) {
        return;
      }
      if (!out.empty()) {
        out += ", ";
      }
      out += name;
    };
    add(outputState, "output state");
    add(tearingPolicy, "tearing policy");
    add(directScanoutPolicy, "direct scanout policy");
    add(workspaceInventory, "workspace inventory");
    add(workspaceLayout, "workspace layout");
    add(sceneBlur, "scene blur");
    add(viewChrome, "view chrome");
    add(internalUi, "internal UI");
    add(animation, "animation state");
    add(layerEffects, "layer effects");
    add(input, "input");
    add(overviewPresentation, "overview presentation");
    add(effects, "effects");
    add(dialogAttachment, "dialog attachment");
    return out;
  }
} // namespace umbriel
