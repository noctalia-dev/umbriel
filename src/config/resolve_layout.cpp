#include "config/resolve_layout.h"

#include "config/resolve_outputs.h"

#include <algorithm>
#include <optional>

namespace umbriel {

  namespace {

    int tabBarGap(const Config& config, int layoutGap) {
      const AppearanceConfig::TabBar& bar = config.appearance.tabBar;
      if (bar.attach != TabBarAttach::None) {
        return 0;
      }
      return bar.gap < 0 ? layoutGap : bar.gap;
    }

    UnderfullStripAlign resolveUnderfullStrip(
        std::optional<UnderfullStripAlign> alignment, std::optional<bool> center, UnderfullStripAlign inherited
    ) {
      if (alignment) {
        return *alignment;
      }
      if (center) {
        return *center ? UnderfullStripAlign::Center : UnderfullStripAlign::Start;
      }
      return inherited;
    }

    template <typename T> void overwrite(T& target, const std::optional<T>& value) {
      if (value) {
        target = *value;
      }
    }

    // Tile spacing uses the global border width, never a window rule's, so a decoration rule cannot rearrange tiles.
    void deriveSpacing(const Config& config, ResolvedLayoutConfig& resolved) {
      resolved.tabs.barGap = tabBarGap(config, resolved.gap);
      const int borderWidth = config.appearance.totalBorderWidth();
      resolved.totalGap = resolved.gap + 2 * borderWidth;
      resolved.edgePad = resolved.gap + borderWidth;
    }

    void applyWorkspaceLayoutOverrides(
        const Config& config, ResolvedLayoutConfig& resolved, const WorkspaceLayoutOverrides& overrides
    ) {
      overwrite(resolved.mode, overrides.mode);
      overwrite(resolved.gap, overrides.gap);
      overwrite(resolved.struts.left, overrides.struts.left);
      overwrite(resolved.struts.right, overrides.struts.right);
      overwrite(resolved.struts.top, overrides.struts.top);
      overwrite(resolved.struts.bottom, overrides.struts.bottom);
      overwrite(resolved.extentPresets, overrides.extentPresets);
      overwrite(resolved.newExitsFullscreen, overrides.newExitsFullscreen);
      overwrite(resolved.clientMaximize, overrides.clientMaximize);
      overwrite(resolved.newFloatingPlacement, overrides.newFloatingPlacement);

      const auto& scrolling = overrides.scrolling;
      if (scrolling.defaultExtentFraction) {
        resolved.scrolling.defaultExtentFraction = scrolling.defaultExtentFraction;
      }
      resolved.scrolling.underfullStrip = resolveUnderfullStrip(
          scrolling.underfullStripAlign, scrolling.centerUnderfullStrip, resolved.scrolling.underfullStrip
      );
      overwrite(resolved.scrolling.centerFocused, scrolling.centerFocused);
      overwrite(resolved.scrolling.centerOnOverviewSelect, scrolling.centerOnOverviewSelect);

      overwrite(resolved.dwindle.preserveSplit, overrides.dwindle.preserveSplit);
      overwrite(resolved.dwindle.newTowardCursor, overrides.dwindle.newTowardCursor);

      overwrite(resolved.master.defaultWidthFraction, overrides.master.defaultWidthFraction);
      overwrite(resolved.master.newOnTop, overrides.master.newOnTop);
      overwrite(resolved.master.newBecomesMaster, overrides.master.newBecomesMaster);
      overwrite(resolved.master.position, overrides.master.position);

      overwrite(resolved.stacking.dropZones, overrides.stacking.dropZones);
      for (const auto member : kDropZoneActionMembers) {
        if (const std::optional<DropZoneAction>& action = overrides.stacking.dropZoneActions.*member) {
          resolved.stacking.dropZoneActions.*member = action;
        }
      }

      overwrite(resolved.tabs.defaultDisplay, overrides.tabs.defaultDisplay);
      overwrite(resolved.tabs.newTabPosition, overrides.tabs.newTabPosition);
      overwrite(resolved.tabs.wrapFocus, overrides.tabs.wrapFocus);
      overwrite(resolved.tabs.scrollSwitchesTabs, overrides.tabs.scrollSwitchesTabs);
      overwrite(resolved.tabs.middleClickCloses, overrides.tabs.middleClickCloses);

      deriveSpacing(config, resolved);
    }

  } // namespace

  ResolvedLayoutConfig resolveGlobalLayout(const Config& config) {
    ResolvedLayoutConfig resolved;
    resolved.mode = config.layout.mode;
    resolved.gap = config.layout.gap;
    resolved.struts = config.layout.struts;
    resolved.extentPresets = config.layout.extentPresets;
    resolved.newExitsFullscreen = config.layout.newExitsFullscreen;
    resolved.clientMaximize = config.layout.clientMaximize;
    resolved.newFloatingPlacement = config.layout.newFloatingPlacement;
    resolved.scrolling.defaultExtentFraction = config.layout.scrolling.defaultExtentFraction;
    resolved.scrolling.underfullStrip = resolveUnderfullStrip(
        config.layout.scrolling.underfullStripAlign, config.layout.scrolling.centerUnderfullStrip,
        resolved.scrolling.underfullStrip
    );
    resolved.scrolling.centerFocused = config.layout.scrolling.centerFocused;
    resolved.scrolling.centerOnOverviewSelect = config.layout.scrolling.centerOnOverviewSelect;
    resolved.dwindle = config.layout.dwindle;
    resolved.master = config.layout.master;
    resolved.stacking = config.layout.stacking;
    resolved.tabs.defaultDisplay = config.layout.tabs.defaultDisplay;
    resolved.tabs.newTabPosition = config.layout.tabs.newTabPosition;
    resolved.tabs.wrapFocus = config.layout.tabs.wrapFocus;
    resolved.tabs.scrollSwitchesTabs = config.layout.tabs.scrollSwitchesTabs;
    resolved.tabs.middleClickCloses = config.layout.tabs.middleClickCloses;
    resolved.tabs.barHeight = config.appearance.tabBar.height;
    resolved.tabs.barPosition = config.appearance.tabBar.position;
    resolved.tabs.hideWhenSingle = config.appearance.tabBar.hideWhenSingle;
    resolved.tabs.barVisible = config.appearance.tabBar.visible;
    deriveSpacing(config, resolved);
    return resolved;
  }

  ResolvedLayoutConfig resolveScratchpadLayout(const Config& config, std::string_view name) {
    ResolvedLayoutConfig resolved = resolveGlobalLayout(config);
    resolved.mode = LayoutMode::Stacking;
    if (const auto definition = std::ranges::find(config.scratchpads, name, &ScratchpadConfig::name);
        definition != config.scratchpads.end()) {
      applyWorkspaceLayoutOverrides(config, resolved, definition->layout);
    }
    return resolved;
  }

  namespace {
    ResolvedLayoutConfig resolveWorkspaceLayoutImpl(
        const Config& config, const OutputIdentity* identity, std::optional<std::string_view> name,
        std::optional<size_t> index
    ) {
      ResolvedLayoutConfig resolved = resolveGlobalLayout(config);
      const OutputRule* output = identity != nullptr ? findOutputRule(config, *identity) : nullptr;
      if (output != nullptr) {
        if (output->layout.mode) {
          resolved.mode = *output->layout.mode;
        }
        if (output->layout.scrolling.defaultExtentFraction) {
          resolved.scrolling.defaultExtentFraction = output->layout.scrolling.defaultExtentFraction;
        }
        if (output->layout.scrolling.underfullStripAlign) {
          resolved.scrolling.underfullStrip = *output->layout.scrolling.underfullStripAlign;
        }
        resolved.scrolling.direction = output->workspaceAxis == WorkspaceAxis::Horizontal
            ? ScrollingDirection::Vertical
            : ScrollingDirection::Horizontal;
      }
      // Apply unscoped index rules and global named rules first, then output-scoped index rules.
      for (const auto& rule : config.workspaceRules) {
        const bool indexMatch =
            rule.index && index && rule.output.empty() && static_cast<size_t>(*rule.index - 1) == *index;
        const bool nameMatch = !rule.index && name && rule.name == *name;
        if (indexMatch || nameMatch) {
          applyWorkspaceLayoutOverrides(config, resolved, rule.layout);
        }
      }
      if (identity != nullptr && index) {
        for (const auto& rule : config.workspaceRules) {
          if (rule.index
              && !rule.output.empty()
              && outputNameMatch(*identity, rule.output) != OutputNameMatch::None
              && static_cast<size_t>(*rule.index - 1) == *index) {
            applyWorkspaceLayoutOverrides(config, resolved, rule.layout);
          }
        }
      }
      return resolved;
    }
  } // namespace

  ResolvedLayoutConfig
  resolveWorkspaceLayout(const Config& config, const OutputIdentity& identity, std::string_view name, size_t index) {
    return resolveWorkspaceLayoutImpl(config, &identity, name, index);
  }

  ResolvedLayoutConfig resolveDetachedWorkspaceLayout(const Config& config, std::string_view name) {
    return resolveWorkspaceLayoutImpl(config, nullptr, name, std::nullopt);
  }

  ResolvedLayoutConfig
  resolveUnnamedWorkspaceLayout(const Config& config, const OutputIdentity& identity, size_t index) {
    return resolveWorkspaceLayoutImpl(config, &identity, std::nullopt, index);
  }

} // namespace umbriel
