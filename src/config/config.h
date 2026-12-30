#pragma once

#include "config/animation.h"
#include "config/appearance.h"
#include "config/capture.h"
#include "config/colors.h"
#include "config/config_diag.h"
#include "config/effects.h"
#include "config/general.h"
#include "config/global_shortcuts.h"
#include "config/hot_zones.h"
#include "config/input.h"
#include "config/keybind.h"
#include "config/layout.h"
#include "config/outputs.h"
#include "config/overview.h"
#include "config/rules.h"
#include "config/workspaces.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace umbriel {

  struct ConfigReloadResult;

  struct Config {
    ColorsConfig colors;
    AppearanceConfig appearance;
    AnimationConfig animation;
    Effects effects;
    OverviewConfig overview;
    HotCornersConfig hotCorners;
    HotEdgesConfig hotEdges;
    LayoutConfig layout;
    WorkspacesConfig workspaces;
    ScreenshotConfig screenshot;
    ScreenCastConfig screenCast;
    GeneralConfig general;
    DrmConfig drm;
    EnvironmentConfig environment;
    EventsConfig events;
    InputConfig input;
    std::vector<Keybind> keybinds;
    GlobalShortcutOverrides globalShortcuts;
    std::vector<OutputRule> outputs;
    std::vector<WindowRule> windowRules;
    std::vector<LayerRule> layerRules;
    std::vector<SecurityContextRule> securityContextRules;
    std::vector<ScratchpadConfig> scratchpads;   // [[scratchpad]] definitions
    std::vector<WorkspaceConfig> workspaceRules; // [[workspace]] declarations and layout rules

    // Clear `layout.gap` outside decoration edges: borders are drawn outside the
    // surface, so tile spacing and usable-area insets include total border width.
    int layoutGap() const { return layout.gap + 2 * appearance.totalBorderWidth(); }
    int layoutEdgePad() const { return layout.gap + appearance.totalBorderWidth(); }

    // Capabilities are manager-wide, so a window rule may require blur even when the default is off.
    bool clientBlurAvailable() const {
      return appearance.blur.enabled
          && (appearance.blur.clientRequests || std::ranges::any_of(windowRules, [](const WindowRule& rule) {
                return rule.blurClientRequests.value_or(false);
              }));
    }

    // True when any surface may sample the cached background blur, so every
    // output has to keep its optimized blur node alive.
    bool optimizedBlurNeeded() const {
      if (appearance.blur.optimized) {
        return true;
      }
      for (const WindowRule& rule : windowRules) {
        if (rule.blurOptimized.value_or(false)) {
          return true;
        }
      }
      return std::ranges::any_of(layerRules, [](const LayerRule& rule) { return rule.optimized.value_or(false); });
    }

    bool operator==(const Config&) const = default;
  };

  const Config& config();
  // Write each load's diagnostics to the log. The compositor switches this on before loading; the CLI leaves it off
  // and prints from `configDiagnostics()`, and a refused override logs nothing because its load is rolled back.
  void setConfigDiagnosticLogging(bool enabled);
  void loadConfig(const char* explicitPath, const char* overridesPath = nullptr);
  ConfigReloadResult replaceConfig(const std::filesystem::path& explicitPath, std::string& errors);
  ConfigReloadResult reloadConfig();
  const std::vector<std::filesystem::path>& configWatchPaths();
  const std::vector<ConfigDiagnostic>& configDiagnostics();
  const std::filesystem::path& configRootPath();
  bool configFileMissing();
  bool configHasMissingIncludes();

} // namespace umbriel
