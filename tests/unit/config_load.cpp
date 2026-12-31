#include "check.h"
#include "config/action_specs.h"
#include "config/effect_actions.h"
#include "config/overrides.h"
#include "config/resolve_layout.h"
#include "config/resolve_rules.h"
#include "config/resolve_workspaces.h"
#include "config/store.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <linux/input-event-codes.h>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

using umbriel::ConfigDiagnostic;
using umbriel::ConfigStore;
using umbriel::ContentType;
using umbriel::DropZoneAction;
using umbriel::HdrMode;
using umbriel::LayoutMode;
using umbriel::ModifierKey;
using umbriel::ModRightDoubleClick;
using umbriel::SdrGamut;
using umbriel::SdrTransfer;
using umbriel::TrackLayout;
using umbriel::VrrMode;
using umbriel::WindowDragToggle;

namespace {
  bool containsDiagnostic(const ConfigStore& store, const std::string& text) {
    return std::ranges::any_of(store.diagnostics(), [&text](const ConfigDiagnostic& diagnostic) {
      return diagnostic.message.contains(text);
    });
  }

  void setFileMtime(const std::filesystem::path& path, long seconds) {
    const timespec times[2] = {{.tv_sec = seconds, .tv_nsec = 0}, {.tv_sec = seconds, .tv_nsec = 0}};
    utimensat(AT_FDCWD, path.c_str(), times, 0);
  }

  class TempConfig {
  public:
    TempConfig()
        : m_path(
              std::filesystem::temp_directory_path() / ("umbriel-config-load-" + std::to_string(getpid()) + ".toml")
          ),
          m_includePath(m_path.string() + ".include") {
      std::filesystem::remove(m_includePath);
    }
    ~TempConfig() {
      std::filesystem::remove(m_path);
      std::filesystem::remove(m_includePath);
    }

    TempConfig(const TempConfig&) = delete;
    TempConfig& operator=(const TempConfig&) = delete;

    void write(const std::string& contents) const {
      std::ofstream stream(m_path);
      stream << contents;
    }

    void writeInclude(const std::string& contents) const {
      std::ofstream stream(m_includePath);
      stream << contents;
    }

    const std::filesystem::path& path() const { return m_path; }
    std::string includeName() const { return m_includePath.filename().string(); }

  private:
    std::filesystem::path m_path;
    std::filesystem::path m_includePath;
  };

  class TempConfigTree {
  public:
    TempConfigTree()
        : m_path(std::filesystem::temp_directory_path() / ("umbriel-config-tree-" + std::to_string(getpid()))) {
      std::filesystem::remove_all(m_path);
      std::filesystem::create_directories(m_path);
    }
    ~TempConfigTree() { std::filesystem::remove_all(m_path); }

    void write(const std::filesystem::path& relativePath, const std::string& contents) const {
      const std::filesystem::path path = m_path / relativePath;
      std::filesystem::create_directories(path.parent_path());
      std::ofstream stream(path);
      stream << contents;
    }

    std::filesystem::path path(const std::filesystem::path& relativePath) const { return m_path / relativePath; }

  private:
    std::filesystem::path m_path;
  };

  class ScopedEnvironment {
  public:
    ScopedEnvironment(const char* name, const std::string& value) : m_name(name) {
      if (const char* previous = std::getenv(name)) {
        m_previous = previous;
      }
      setenv(name, value.c_str(), 1);
    }
    ~ScopedEnvironment() {
      if (m_previous) {
        setenv(m_name.c_str(), m_previous->c_str(), 1);
      } else {
        unsetenv(m_name.c_str());
      }
    }

  private:
    std::string m_name;
    std::optional<std::string> m_previous;
  };
} // namespace

UMBRIEL_TEST(defaultConfigLookupPrefersUserThenSystem) {
  const TempConfigTree tree;
  const std::filesystem::path userHome = tree.path("user");
  const std::filesystem::path systemDir = tree.path("system");
  const std::filesystem::path systemConfig = systemDir / "umbriel/config.toml";
  const std::filesystem::path userConfig = userHome / "umbriel/config.toml";
  tree.write("system/umbriel/config.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", userHome.string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", systemDir.string());

  ConfigStore& store = umbriel::configStore();
  store.load(nullptr);

  CHECK_EQ(store.rootPath(), systemConfig);
  CHECK_EQ(store.config().layout.gap, 17);
  CHECK(!store.fileMissing());

  tree.write("user/umbriel/config.toml", "[layout]\ngap = 19\n");
  store.load(nullptr);

  CHECK_EQ(store.rootPath(), userConfig);
  CHECK_EQ(store.config().layout.gap, 19);
  CHECK(!store.fileMissing());
}

UMBRIEL_TEST(namedDesktopProfileFollowsSystemConfigAndRetainsOverridesOnReload) {
  const TempConfigTree tree;
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", tree.path("user").string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", tree.path("system").string());
  const ScopedEnvironment packaged("UMBRIEL_DEFAULT_CONFIG", UMBRIEL_EXAMPLE_CONFIG);
  const auto profile = tree.path("desktop.toml");
  tree.write(profile, "[include]\nfiles = [\"$UMBRIEL_DEFAULT_CONFIG\"]\n[layout]\ngap = 13\n");
  tree.write("overrides.toml", "[layout]\ngap = 23\n");
  ConfigStore& store = umbriel::configStore();
  {
    const ScopedEnvironment desktop("UMBRIEL_DESKTOP_ID", "sample");
    const ScopedEnvironment config("UMBRIEL_DESKTOP_CONFIG", profile.string());
    store.load(nullptr, tree.path("overrides.toml").c_str());
    CHECK_EQ(store.rootPath(), profile);
    CHECK(
        std::ranges::find(store.watchPaths(), std::filesystem::path(UMBRIEL_EXAMPLE_CONFIG)) != store.watchPaths().end()
    );
    CHECK_EQ(store.baseConfig().layout.gap, 13);
    CHECK_EQ(store.config().layout.gap, 23);
  }

  const auto system = tree.path("system/umbriel/config.toml");
  const auto user = tree.path("user/umbriel/config.toml");
  tree.write(system, "[layout]\ngap = 17\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.rootPath(), system);
  CHECK_EQ(store.baseConfig().layout.gap, 17);
  tree.write(user, "[layout]\ngap = 19\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.rootPath(), user);
  CHECK_EQ(store.baseConfig().layout.gap, 19);
  std::filesystem::remove(user);
  tree.write(system, "[layout\n");
  CHECK(!store.reload().success);
  CHECK_EQ(store.baseConfig().layout.gap, 19);
  std::filesystem::remove(system);
  CHECK(store.reload().success);
  CHECK_EQ(store.rootPath(), profile);
  CHECK_EQ(store.baseConfig().layout.gap, 13);
  CHECK_EQ(store.config().layout.gap, 23);
}

UMBRIEL_TEST(desktopProfileRequiresNamedImplicitLookupAndAbsolutePath) {
  const TempConfigTree tree;
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", tree.path("user").string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", tree.path("system").string());
  const auto profile = tree.path("desktop.toml");
  tree.write(profile, "[layout]\ngap = 13\n");
  tree.write("explicit.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment config("UMBRIEL_DESKTOP_CONFIG", profile.string());
  ConfigStore& store = umbriel::configStore();
  {
    const ScopedEnvironment unnamed("UMBRIEL_DESKTOP_ID", "");
    store.load(nullptr);
    CHECK(store.rootPath() != profile);
  }
  const ScopedEnvironment desktop("UMBRIEL_DESKTOP_ID", "sample");
  store.load(tree.path("explicit.toml").c_str());
  CHECK_EQ(store.config().layout.gap, 17);
  const auto relativePath = std::filesystem::relative(profile);
  const ScopedEnvironment relative("UMBRIEL_DESKTOP_CONFIG", relativePath.string());
  store.load(nullptr);
  CHECK(std::ranges::find(store.watchPaths(), relativePath) == store.watchPaths().end());
  CHECK(store.rootPath() != profile);
}

UMBRIEL_TEST(implicitConfigReloadAdoptsAndReleasesHigherPriorityUserPath) {
  const TempConfigTree tree;
  const std::filesystem::path userHome = tree.path("user");
  const std::filesystem::path systemDir = tree.path("system");
  const std::filesystem::path systemConfig = systemDir / "umbriel/config.toml";
  const std::filesystem::path userConfig = userHome / "umbriel/config.toml";
  tree.write("system/umbriel/config.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", userHome.string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", systemDir.string());

  ConfigStore& store = umbriel::configStore();
  store.load(nullptr);

  CHECK_EQ(store.rootPath(), systemConfig);
  CHECK_EQ(store.config().layout.gap, 17);

  tree.write("user/umbriel/config.toml", "[layout]\ngap = 19\n");
  const umbriel::ConfigReloadResult adopted = store.reload();

  CHECK(adopted.success);
  CHECK_EQ(store.rootPath(), userConfig);
  CHECK_EQ(store.config().layout.gap, 19);

  std::filesystem::remove(userConfig);
  const umbriel::ConfigReloadResult released = store.reload();

  CHECK(released.success);
  CHECK_EQ(store.rootPath(), systemConfig);
  CHECK_EQ(store.config().layout.gap, 17);
}

UMBRIEL_TEST(malformedNewUserConfigKeepsActiveSystemConfigAndRetriesAfterCorrection) {
  const TempConfigTree tree;
  const std::filesystem::path userHome = tree.path("user");
  const std::filesystem::path systemDir = tree.path("system");
  const std::filesystem::path systemConfig = systemDir / "umbriel/config.toml";
  const std::filesystem::path userConfig = userHome / "umbriel/config.toml";
  tree.write("system/umbriel/config.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", userHome.string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", systemDir.string());

  ConfigStore& store = umbriel::configStore();
  store.load(nullptr);
  const uint64_t generation = store.generation();

  tree.write("user/umbriel/config.toml", "[layout\n");
  const umbriel::ConfigReloadResult malformed = store.reload();

  CHECK(!malformed.success);
  CHECK_EQ(store.rootPath(), systemConfig);
  CHECK_EQ(store.config().layout.gap, 17);
  CHECK_EQ(store.generation(), generation);
  CHECK(std::ranges::find(store.watchPaths(), userConfig) != store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), systemConfig) != store.watchPaths().end());

  tree.write("user/umbriel/config.toml", "[layout]\ngap = 19\n");
  const umbriel::ConfigReloadResult corrected = store.reload();

  CHECK(corrected.success);
  CHECK_EQ(store.rootPath(), userConfig);
  CHECK_EQ(store.config().layout.gap, 19);
  CHECK_EQ(store.generation(), generation + 1);
}

UMBRIEL_TEST(implicitConfigReloadKeepsCandidatesCapturedAtInitialLoad) {
  const TempConfigTree tree;
  const std::filesystem::path initialUserHome = tree.path("initial-user");
  const std::filesystem::path changedUserHome = tree.path("changed-user");
  const std::filesystem::path systemDir = tree.path("system");
  const std::filesystem::path systemConfig = systemDir / "umbriel/config.toml";
  const std::filesystem::path changedUserConfig = changedUserHome / "umbriel/config.toml";
  tree.write("system/umbriel/config.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", initialUserHome.string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", systemDir.string());

  ConfigStore& store = umbriel::configStore();
  store.load(nullptr);
  const std::vector<std::filesystem::path> initialWatchPaths = store.watchPaths();

  tree.write("changed-user/umbriel/config.toml", "[layout]\ngap = 29\n");
  const ScopedEnvironment changedConfigHome("XDG_CONFIG_HOME", changedUserHome.string());
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.rootPath(), systemConfig);
  CHECK_EQ(store.config().layout.gap, 17);
  CHECK_EQ(store.watchPaths(), initialWatchPaths);
  CHECK(std::ranges::find(store.watchPaths(), changedUserConfig) == store.watchPaths().end());
}

UMBRIEL_TEST(explicitConfigReloadStaysPinnedWhenUserConfigAppears) {
  const TempConfigTree tree;
  const std::filesystem::path userHome = tree.path("user");
  const std::filesystem::path systemDir = tree.path("system");
  const std::filesystem::path explicitConfig = tree.path("chosen.toml");
  tree.write("chosen.toml", "[layout]\ngap = 23\n");
  tree.write("system/umbriel/config.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", userHome.string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", systemDir.string());

  ConfigStore& store = umbriel::configStore();
  const std::string explicitPath = explicitConfig.string();
  store.load(explicitPath.c_str());

  CHECK_EQ(store.rootPath(), explicitConfig);
  CHECK_EQ(store.config().layout.gap, 23);

  tree.write("user/umbriel/config.toml", "[layout]\ngap = 29\n");
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.rootPath(), explicitConfig);
  CHECK_EQ(store.config().layout.gap, 23);
}

UMBRIEL_TEST(sharedLayoutAndNumberReadersPreserveConfigBehavior) {
  const TempConfig file;
  file.write(R"(
unknown_root_key = true
[general]
prefer_no_csd = false

[appearance]
prefer_no_csd = true


[layout]
mode = "dwindle"
extent_presets = [0.05, 0.5, 2.0]

[layout.scrolling]
center_underfull_strip = false
always_center_single_column = true
[layout.dwindle]
preserve_split = true

[output.DP-1]
workspaces = ["dev"]
scale = 9.0

[[workspace]]
name = "dev"

[workspace.layout]
mode = "scrolling"
extent_presets = [0.25, 0.75]

[workspace.layout.scrolling]
center_underfull_strip = true
[workspace.layout.dwindle]
preserve_split = false
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(store.config().layout.mode == LayoutMode::Dwindle);
  CHECK_EQ(store.config().layout.extentPresets.size(), size_t{3});
  CHECK_EQ(store.config().layout.extentPresets[0], 0.1);
  CHECK_EQ(store.config().layout.extentPresets[1], 0.5);
  // Above 1.0 loads unclamped (scrolling columns may span several viewports); only the 0.1 floor clamps here.
  CHECK_EQ(store.config().layout.extentPresets[2], 2.0);
  CHECK(!store.config().layout.scrolling.centerUnderfullStrip);
  CHECK(store.config().layout.dwindle.preserveSplit);
  CHECK(store.config().appearance.preferNoCsd);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].scale.has_value());
  CHECK_EQ(*store.config().outputs[0].scale, 4.0);
  CHECK_EQ(store.config().workspaceRules.size(), size_t{1});
  CHECK(store.config().workspaceRules[0].layout.mode == LayoutMode::Scrolling);
  CHECK(store.config().workspaceRules[0].layout.extentPresets.has_value());
  CHECK_EQ(store.config().workspaceRules[0].layout.extentPresets->size(), size_t{2});
  CHECK(store.config().workspaceRules[0].layout.scrolling.centerUnderfullStrip == true);
  CHECK(store.config().workspaceRules[0].layout.dwindle.preserveSplit == false);
  CHECK(containsDiagnostic(store, "unknown key unknown_root_key"));
  CHECK(containsDiagnostic(store, "output.DP-1.scale = 9"));
  CHECK(containsDiagnostic(store, "unknown key layout.scrolling.always_center_single_column"));
  CHECK(containsDiagnostic(store, "unknown key general.prefer_no_csd"));
}

UMBRIEL_TEST(rejectsRemovedWidthPresetKey) {
  const TempConfig file;
  file.write("[layout]\nwidth_presets = [0.75]\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().layout.extentPresets.size(), size_t{3});
  CHECK(containsDiagnostic(store, "unknown key layout.width_presets"));
}

UMBRIEL_TEST(misspelledRuleMatchKeyDropsRule) {
  const TempConfig file;
  file.write(R"(
[[window_rule]]
match = { app_id = "foot", titel = "x" }
default_floating = true

[[layer_rule]]
match = { namespace = "bar", layerr = "top" }
blur = true
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(store.config().layerRules.empty());
}

UMBRIEL_TEST(backgroundDefaultsOpaque) {
  const umbriel::Config config;
  CHECK_EQ(config.colors.background[3], 1.0F);
}

UMBRIEL_TEST(scratchpadDefinitionsLoadUniqueNames) {
  const TempConfig file;
  file.write(R"(
[[scratchpad]]
name = "term"

[[scratchpad]]
name = "music"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.config().scratchpads.size(), size_t{2});
  CHECK_EQ(store.config().scratchpads[0].name, std::string{"term"});
  CHECK_EQ(store.config().scratchpads[1].name, std::string{"music"});
  CHECK(!containsDiagnostic(store, "unknown key scratchpad"));
}

UMBRIEL_TEST(scratchpadDefinitionsLoadSpawnWhenEmpty) {
  const TempConfig file;
  file.write(R"(
[[scratchpad]]
name = "sysmon"
spawn_when_empty = "kitty --class btop btop"

[[scratchpad]]
name = "music"

[[scratchpad]]
name = "todo"
spawn_when_empty = 7
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.config().scratchpads.size(), size_t{3});
  CHECK_EQ(store.config().scratchpads[0].spawnWhenEmpty, std::string{"kitty --class btop btop"});
  CHECK(store.config().scratchpads[1].spawnWhenEmpty.empty());
  CHECK(store.config().scratchpads[2].spawnWhenEmpty.empty());
  CHECK(containsDiagnostic(store, "ignoring scratchpad[2].spawn_when_empty (expected string)"));
}

UMBRIEL_TEST(scratchpadProportionalSizeIsAnOptionalBoolean) {
  const TempConfig file;
  file.write(R"(
[[scratchpad]]
name = "term"
proportional_size = true

[[scratchpad]]
name = "music"

[[scratchpad]]
name = "notes"
proportional_size = false

[[scratchpad]]
name = "invalid"
proportional_size = "true"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().scratchpads.size(), size_t{4});
  CHECK(store.config().scratchpads[0].proportionalSize);
  CHECK(!store.config().scratchpads[1].proportionalSize);
  CHECK(!store.config().scratchpads[2].proportionalSize);
  CHECK(!store.config().scratchpads[3].proportionalSize);
  CHECK(containsDiagnostic(store, "ignoring scratchpad[3].proportional_size (expected boolean)"));
}

UMBRIEL_TEST(scratchpadHideWhenEmptyIsAnOptionalBoolean) {
  const TempConfig file;
  file.write(R"(
[[scratchpad]]
name = "term"
hide_when_empty = true

[[scratchpad]]
name = "music"

[[scratchpad]]
name = "invalid"
hide_when_empty = "true"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().scratchpads.size(), size_t{3});
  CHECK(store.config().scratchpads[0].hideWhenEmpty);
  CHECK(!store.config().scratchpads[1].hideWhenEmpty);
  CHECK(!store.config().scratchpads[2].hideWhenEmpty);
  CHECK(containsDiagnostic(store, "ignoring scratchpad[2].hide_when_empty (expected boolean)"));
}

UMBRIEL_TEST(scratchpadDefinitionsRequireValidUniqueNames) {
  const TempConfig file;
  file.write("[[scratchpad]]\nname = \"kept\"\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  const umbriel::Config previous = store.config();

  const std::array invalid{
      std::pair{
          std::string{"scratchpad = \"named\"\n"}, std::string{"scratchpad must be a [[scratchpad]] array of tables"}
      },
      std::pair{std::string{"[[scratchpad]]\n"}, std::string{"scratchpad[0] must set name"}},
      std::pair{std::string{"[[scratchpad]]\nname = 7\n"}, std::string{"scratchpad[0].name must be a string"}},
      std::pair{std::string{"[[scratchpad]]\nname = \"\"\n"}, std::string{"scratchpad[0].name must not be empty"}},
      std::pair{
          std::string{"[[scratchpad]]\nname = \"default\"\n"},
          std::string{"scratchpad[0].name 'default' is reserved for the implicit scratchpad"}
      },
      std::pair{
          std::string{"[[scratchpad]]\nname = \"term\"\n[[scratchpad]]\nname = \"term\"\n"},
          std::string{"scratchpad[1].name duplicates scratchpad name 'term'"}
      },
  };

  for (const auto& [contents, expectedDiagnostic] : invalid) {
    file.write(contents);
    const umbriel::ConfigReloadResult result = store.reload();
    CHECK(!result.success);
    CHECK(store.config() == previous);
    CHECK(containsDiagnostic(store, expectedDiagnostic));
  }
}

UMBRIEL_TEST(scratchpadDefinitionsReportUnknownKeysWithoutDiscardingTheEntry) {
  const TempConfig file;
  file.write(R"(
[[scratchpad]]
name = "term"
output = "DP-1"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.config().scratchpads.size(), size_t{1});
  CHECK_EQ(store.config().scratchpads[0].name, std::string{"term"});
  CHECK(containsDiagnostic(store, "unknown key scratchpad[0].output"));
}

UMBRIEL_TEST(implicitScratchpadActionsAcceptOnlyTheDefaultTarget) {
  const TempConfig file;
  file.write(R"(
[keybinds]
"Mod+1" = "scratchpad-toggle"
"Mod+2" = "window-move-to-scratchpad default"
"Mod+3" = "scratchpad-focus-next other"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  const auto countTarget = [&](std::string_view name) {
    size_t count = 0;
    for (const auto& keybind : store.config().keybinds) {
      const auto* target = umbriel::payloadIf<umbriel::ScratchpadArg>(keybind);
      count += target != nullptr && target->name == name ? 1U : 0U;
    }
    return count;
  };

  CHECK(result.success);
  CHECK(store.config().scratchpads.empty());
  CHECK_EQ(countTarget(""), size_t{1});
  CHECK_EQ(countTarget("default"), size_t{1});
  CHECK_EQ(countTarget("other"), size_t{0});
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+3' (unknown scratchpad 'other')"));
}

UMBRIEL_TEST(namedScratchpadActionsRequireAConfiguredName) {
  const TempConfig file;
  file.write(R"(
[[scratchpad]]
name = "term"

[keybinds]
"Mod+1" = "window-restore-from-scratchpad"
"Mod+2" = "window-toggle-scratchpad term"
"Mod+3" = "scratchpad-toggle missing"
"Mod+4" = "window-move-to-scratchpad default"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  const auto countTarget = [&](std::string_view name) {
    size_t count = 0;
    for (const auto& keybind : store.config().keybinds) {
      const auto* target = umbriel::payloadIf<umbriel::ScratchpadArg>(keybind);
      count += target != nullptr && target->name == name ? 1U : 0U;
    }
    return count;
  };

  CHECK(result.success);
  CHECK_EQ(store.config().scratchpads.size(), size_t{1});
  CHECK_EQ(countTarget(""), size_t{0});
  CHECK_EQ(countTarget("term"), size_t{1});
  CHECK_EQ(countTarget("missing"), size_t{0});
  CHECK_EQ(countTarget("default"), size_t{0});
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+1' (scratchpad name required)"));
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+3' (unknown scratchpad 'missing')"));
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+4' (unknown scratchpad 'default')"));
}

UMBRIEL_TEST(dwindlePreserveSplitDefaultsToFalse) {
  const TempConfig file;
  file.write("[layout]\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(!store.config().layout.dwindle.preserveSplit);
}

UMBRIEL_TEST(layoutStrutsLoadGloballyAndPerWorkspace) {
  const TempConfig file;
  file.write(R"(
[layout.struts]
left = -12
right = 24
top = 36
bottom = -48
surprise = 1

[output.DP-1]
workspaces = ["dev"]

[[workspace]]
name = "dev"

[workspace.layout.struts]
left = 50
bottom = -8
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.config().layout.struts.left, -12);
  CHECK_EQ(store.config().layout.struts.right, 24);
  CHECK_EQ(store.config().layout.struts.top, 36);
  CHECK_EQ(store.config().layout.struts.bottom, -48);
  CHECK_EQ(store.config().workspaceRules.size(), size_t{1});
  const auto& overrides = store.config().workspaceRules[0].layout.struts;
  CHECK(overrides.left.has_value());
  CHECK_EQ(*overrides.left, 50);
  CHECK(!overrides.right.has_value());
  CHECK(!overrides.top.has_value());
  CHECK(overrides.bottom.has_value());
  CHECK_EQ(*overrides.bottom, -8);
  CHECK(containsDiagnostic(store, "unknown key layout.struts.surprise"));
}

UMBRIEL_TEST(masterLayoutReadersLoadGlobalAndWorkspaceSettings) {
  const TempConfig file;
  file.write(R"(
[layout]
mode = "master"

[layout.master]
position = "right"
default_width_fraction = 0.05
new_on_top = false
new_becomes_master = true
surprise = true

[output.DP-1]
workspaces = ["dev"]

[[workspace]]
name = "dev"

[workspace.layout.master]
position = "left"
default_width_fraction = 0.7
new_on_top = true
new_becomes_master = false
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(store.config().layout.mode == LayoutMode::Master);
  CHECK(store.config().layout.master.position == umbriel::MasterPosition::Right);
  CHECK_EQ(store.config().layout.master.defaultWidthFraction, 0.1);
  CHECK(!store.config().layout.master.newOnTop);
  CHECK(store.config().layout.master.newBecomesMaster);
  CHECK_EQ(store.config().workspaceRules.size(), size_t{1});
  CHECK(store.config().workspaceRules[0].layout.master.position == umbriel::MasterPosition::Left);
  CHECK(store.config().workspaceRules[0].layout.master.defaultWidthFraction.has_value());
  CHECK_EQ(*store.config().workspaceRules[0].layout.master.defaultWidthFraction, 0.7);
  CHECK(store.config().workspaceRules[0].layout.master.newOnTop == true);
  CHECK(store.config().workspaceRules[0].layout.master.newBecomesMaster.has_value());
  CHECK(store.config().workspaceRules[0].layout.master.newBecomesMaster == false);
  CHECK(containsDiagnostic(store, "layout.master.default_width_fraction = 0.05 out of range, clamped to 0.1"));
  CHECK(containsDiagnostic(store, "unknown key layout.master.surprise"));
}

UMBRIEL_TEST(tabReadersLoadLayoutAppearanceColorsAndRules) {
  const TempConfig file;
  file.write(R"(
[layout.tabs]
default_display = "tabbed"
new_tab_position = "after_active"
wrap_focus = false
scroll_switches_tabs = false
middle_click_closes = true

[appearance.tab_bar]
attach = "framed"
position = "bottom"
height = 4
font = "Inter Bold 9"
tab_gap = 0
gap = 3
corner_radius = 1
title_format = "{index}: {title}"
title_align = "left"
hide_when_single = true
max_tabs = 5
overflow = "shrink"

[colors.tab_bar]
urgent = "#FF000080"

[output.DP-1]
workspaces = ["dev"]

[[workspace]]
name = "dev"

[workspace.layout.tabs]
default_display = "normal"

[[window_rule]]
match.app_id = "^firefox$"
default_column_display = "tabbed"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  const umbriel::Config& config = store.config();
  CHECK(config.layout.tabs.defaultDisplay == umbriel::ColumnDisplay::Tabbed);
  CHECK(config.layout.tabs.newTabPosition == umbriel::NewTabPosition::AfterActive);
  CHECK(!config.layout.tabs.wrapFocus);
  CHECK(!config.layout.tabs.scrollSwitchesTabs);
  CHECK(config.layout.tabs.middleClickCloses);
  CHECK(config.appearance.tabBar.attach == umbriel::TabBarAttach::Framed);
  CHECK(config.appearance.tabBar.position == umbriel::TabBarPosition::Bottom);
  CHECK_EQ(config.appearance.tabBar.height, 4);
  CHECK_EQ(config.appearance.tabBar.font, std::string{"Inter Bold 9"});
  CHECK_EQ(config.appearance.tabBar.tabGap, 0);
  CHECK_EQ(config.appearance.tabBar.gap, 3);
  CHECK_EQ(config.appearance.tabBar.cornerRadius, 1);
  CHECK_EQ(config.appearance.tabBar.titleFormat, std::string{"{index}: {title}"});
  CHECK(config.appearance.tabBar.titleAlign == umbriel::TitleAlign::Left);
  CHECK(config.appearance.tabBar.hideWhenSingle);
  CHECK_EQ(config.appearance.tabBar.maxTabs, 5);
  CHECK(config.appearance.tabBar.overflow == umbriel::TabOverflow::Shrink);
  CHECK_EQ(config.colors.tabBar.urgent[3], 128.0F / 255.0F);
  CHECK_EQ(config.workspaceRules.size(), size_t{1});
  CHECK(config.workspaceRules[0].layout.tabs.defaultDisplay == umbriel::ColumnDisplay::Normal);
  CHECK_EQ(config.windowRules.size(), size_t{1});
  CHECK(config.windowRules[0].defaultColumnDisplay == umbriel::ColumnDisplay::Tabbed);

  // The bar's space is part of the layout, so resolution carries it with the behavior keys.
  const umbriel::ResolvedLayoutConfig resolved = umbriel::resolveGlobalLayout(config);
  CHECK(resolved.tabs.defaultDisplay == umbriel::ColumnDisplay::Tabbed);
  CHECK_EQ(resolved.tabs.barHeight, 4);
  // A framed bar meets its window, whatever its gap.
  CHECK_EQ(resolved.tabs.barGap, 0);
  CHECK(resolved.tabs.barPosition == umbriel::TabBarPosition::Bottom);
  CHECK(resolved.tabs.hideWhenSingle);
}

UMBRIEL_TEST(onlyAnAttachedTabBarDropsItsGap) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[layout]\ngap = 9\n[appearance.tab_bar]\ngap = 3\n");
  CHECK(store.reload().success);
  CHECK_EQ(umbriel::resolveGlobalLayout(store.config()).tabs.barGap, 3);

  file.write("[layout]\ngap = 9\n[appearance.tab_bar]\nattach = \"joined\"\ngap = 3\n");
  CHECK(store.reload().success);
  CHECK(store.config().appearance.tabBar.attach == umbriel::TabBarAttach::Joined);
  CHECK_EQ(umbriel::resolveGlobalLayout(store.config()).tabs.barGap, 0);

  file.write("[layout]\ngap = 9\n[appearance.tab_bar]\nattach = \"none\"\ngap = -1\ntitle_format = \"\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(umbriel::resolveGlobalLayout(store.config()).tabs.barGap, 9);
  CHECK(store.config().appearance.tabBar.titleFormat.empty());
}

UMBRIEL_TEST(masterPositionAcceptsCenterAndRejectsOtherValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[layout.master]\nposition = \"center\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.master.position == umbriel::MasterPosition::Center);

  file.write("[layout.master]\nposition = \"middle\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.master.position == umbriel::MasterPosition::Left);
}

UMBRIEL_TEST(scrollingDefaultExtentIsOptional) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[layout.scrolling]\ncenter_underfull_strip = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().layout.scrolling.defaultExtentFraction.has_value());

  file.write("[layout.scrolling]\ndefault_extent_fraction = 0.75\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.scrolling.defaultExtentFraction.has_value());
  CHECK_EQ(*store.config().layout.scrolling.defaultExtentFraction, 0.75);

  file.write("[layout.scrolling]\ndefault_width_fraction = 0.25\n");
  CHECK(store.reload().success);
  CHECK(!store.config().layout.scrolling.defaultExtentFraction.has_value());
  CHECK(containsDiagnostic(store, "unknown key layout.scrolling.default_width_fraction"));

  file.write("[layout.scrolling]\ncenter_underfull_strip = true\n");
  CHECK(store.reload().success);
  CHECK(!store.config().layout.scrolling.defaultExtentFraction.has_value());
}

UMBRIEL_TEST(underfullAlignmentOverridesCenteringWithinEachScope) {
  using umbriel::UnderfullStripAlign;
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const auto alignment = [&] { return umbriel::resolveGlobalLayout(store.config()).scrolling.underfullStrip; };

  file.write("[layout.scrolling]\ncenter_underfull_strip = false\n");
  CHECK(store.reload().success);
  CHECK(alignment() == UnderfullStripAlign::Start);
  CHECK(!containsDiagnostic(store, "center_underfull_strip"));

  file.write(R"(
[layout.scrolling]
underfull_strip_align = "right"
center_underfull_strip = true

[[workspace]]
name = "dev"
layout.scrolling.center_underfull_strip = false

[[workspace]]
name = "chat"
layout.scrolling.center_underfull_strip = false
layout.scrolling.underfull_strip_align = "center"
)");
  CHECK(store.reload().success);
  CHECK(alignment() == UnderfullStripAlign::Right);
  CHECK(!containsDiagnostic(store, "underfull"));
  CHECK(
      umbriel::resolveWorkspaceLayout(store.config(), {}, "dev", 0).scrolling.underfullStrip
      == UnderfullStripAlign::Start
  );
  CHECK(
      umbriel::resolveWorkspaceLayout(store.config(), {}, "chat", 1).scrolling.underfullStrip
      == UnderfullStripAlign::Center
  );

  file.write("[layout.scrolling]\ncenter_underfull_strip = false\nunderfull_strip_align = \"start\"\n");
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "underfull_strip_align"));
  CHECK(alignment() == UnderfullStripAlign::Start);
}

UMBRIEL_TEST(outputScrollingDefaultExtentUsesNarrowLayoutScope) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(R"(
[output.DP-1.layout]
mode = "dwindle"
gap = 12

[output.DP-1.layout.scrolling]
default_extent_fraction = 0.05
center_focused = true
)");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].layout.mode == LayoutMode::Dwindle);
  CHECK(store.config().outputs[0].layout.scrolling.defaultExtentFraction.has_value());
  if (store.config().outputs[0].layout.scrolling.defaultExtentFraction) {
    CHECK_EQ(*store.config().outputs[0].layout.scrolling.defaultExtentFraction, 0.1);
  }
  CHECK(containsDiagnostic(
      store, "output.DP-1.layout.scrolling.default_extent_fraction = 0.05 out of range, clamped to 0.1"
  ));
  CHECK(containsDiagnostic(store, "unknown key output.DP-1.layout.gap"));
  CHECK(containsDiagnostic(store, "unknown key output.DP-1.layout.scrolling.center_focused"));

  file.write("[output.DP-1.layout]\nmode = \"tiles\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].layout.mode.has_value());
  CHECK(containsDiagnostic(store, "output.DP-1.layout.mode"));

  file.write("[output.DP-1]\nenabled = true\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].layout.mode.has_value());
  CHECK(!store.config().outputs[0].layout.scrolling.defaultExtentFraction.has_value());
}

UMBRIEL_TEST(outputWorkspaceAxisAcceptsOnlyItsTwoNames) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\nworkspace_axis = \"horizontal\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].workspaceAxis == umbriel::WorkspaceAxis::Horizontal);
  CHECK(!containsDiagnostic(store, "unknown key output.DP-1.workspace_axis"));

  file.write("[output.DP-1]\nworkspace_axis = \"sideways\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].workspaceAxis == umbriel::WorkspaceAxis::Vertical);

  file.write("[output.DP-1]\nworkspace_axis = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].workspaceAxis == umbriel::WorkspaceAxis::Vertical);

  file.write("[output.DP-1]\nenabled = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].workspaceAxis == umbriel::WorkspaceAxis::Vertical);
}

// The configurable strip direction is gone: both spellings are ordinary unknown keys.
UMBRIEL_TEST(scrollingDirectionKeysAreUnknown) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(R"(
[layout.scrolling]
direction = "vertical"

[[workspace]]
index = 1
layout.scrolling.direction = "vertical"
)");
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "unknown key layout.scrolling.direction"));
  CHECK(containsDiagnostic(store, "unknown key workspace[0].layout.scrolling.direction"));
}

UMBRIEL_TEST(centerFocusedReadsItsModeVocabulary) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(R"(
[layout.scrolling]
center_focused = "on_overflow"

[[workspace]]
index = 1
layout.scrolling.center_focused = "always"
)");
  CHECK(store.reload().success);
  CHECK(store.config().layout.scrolling.centerFocused == umbriel::CenterFocusedColumn::OnOverflow);
  CHECK_EQ(store.config().workspaceRules.size(), size_t{1});
  CHECK(store.config().workspaceRules[0].layout.scrolling.centerFocused == umbriel::CenterFocusedColumn::Always);

  file.write("[layout.scrolling]\ncenter_focused = \"sometimes\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.scrolling.centerFocused == umbriel::CenterFocusedColumn::Never);
  CHECK(!containsDiagnostic(store, "unknown key layout.scrolling.center_focused"));
}

UMBRIEL_TEST(modKeyIsUserConfigurable) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[general]\nmod_key = \"Ctrl\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.modKey == ModifierKey::Control);

  file.write("[general]\nmod_key = \"win\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.modKey == ModifierKey::Super);

  file.write("[general]\nmod_key = \"Meta\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().general.modKey.has_value());
}

UMBRIEL_TEST(pressAndReleaseBindsCoexistAndReleaseNeverRepeats) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(
      "[keybinds]\n"
      "\"Mod+Space\" = { action = \"overview-open\", release = \"overview-close\", repeat = true }\n"
      "\"Mod+MouseBack\" = { action = \"spawn unmute\", release = \"spawn mute\" }\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().keybinds.size(), size_t{4});
  CHECK_EQ(std::ranges::count_if(store.config().keybinds, [](const auto& bind) { return bind.onRelease; }), 2);
  for (const auto& bind : store.config().keybinds) {
    CHECK_EQ(bind.repeat, !bind.onRelease);
  }
  CHECK(!containsDiagnostic(store, "duplicate keybind"));
  CHECK(!containsDiagnostic(store, "unknown key"));
  for (const auto& bind : store.config().keybinds) {
    if (bind.mouseButton == BTN_SIDE) {
      CHECK_EQ(std::get<umbriel::SpawnArg>(bind.payload).command, bind.onRelease ? "mute" : "unmute");
    } else {
      CHECK(
          bind.action == (bind.onRelease ? umbriel::KeybindAction::OverviewClose : umbriel::KeybindAction::OverviewOpen)
      );
    }
  }
}

UMBRIEL_TEST(releaseOnlyTablesLoadForKeysMouseButtonsAndSubmaps) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(
      "[keybinds]\n"
      "\"XF86AudioMute\" = { release = \"spawn mute\", repeat = true }\n"
      "\"Mod+MouseBack\" = { release = \"spawn mute\" }\n"
      "\"submap[resize],Mod+H\" = { release = \"submap reset\" }\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().keybinds.size(), size_t{3});
  for (const auto& bind : store.config().keybinds) {
    CHECK(bind.onRelease);
    CHECK(!bind.repeat);
    if (bind.action == umbriel::KeybindAction::Submap) {
      CHECK_EQ(bind.submap, std::string{"resize"});
    }
  }
  CHECK(store.diagnostics().empty());
}

UMBRIEL_TEST(pressAndReleasePhasesShareTableOptions) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(
      "[keybinds]\n"
      "\"Mod+Space\" = { action = \"overview-open\", release = \"overview-close\", "
      "repeat = true, allow_when_locked = true, allow_when_inhibited = true, cooldown_ms = 150, submap = \"resize\" }\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().keybinds.size(), size_t{2});
  for (const auto& bind : store.config().keybinds) {
    CHECK(bind.allowWhenLocked);
    CHECK(bind.allowWhenInhibited);
    CHECK_EQ(bind.cooldownMs, 150);
    CHECK(bind.submapAfter.has_value());
    CHECK_EQ(bind.submapAfter->name, std::string{"resize"});
    CHECK(!bind.repeat);
  }
  CHECK(store.diagnostics().empty());
}

UMBRIEL_TEST(invalidReleaseTablesDoNotInstallEitherPhase) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  for (const std::string_view entry : {
           R"("Mod+Space" = {})",
           R"("Mod+Space" = { action = 42, release = "overview-close" })",
           R"("Mod+Space" = { action = "overview-open", release = true })",
           R"("Mod+Space" = { action = "overview-open", release = "not-an-action" })",
           R"("Mod+Space" = { action = "not-an-action", release = "overview-close" })",
           R"("Mod+Space" = { release = "" })",
           R"("Mod+WheelUp" = { action = "workspace-next", release = "workspace-prev" })",
           R"("Mod" = { release = "spawn launcher" })",
           R"("Mod" = { action = "spawn launcher", release = "spawn launcher" })",
           R"("Mod+MouseMiddle" = { action = "layout-scroll-drag", release = "layout-scroll-drag" })",
           R"("Alt+MouseLeft" = { release = "window-move-drag" })",
           R"("Alt+MouseRight" = { release = "window-resize-drag" })",
       }) {
    file.write("[keybinds]\n" + std::string(entry) + "\n");
    CHECK(store.reload().success);
    CHECK(store.config().keybinds.empty());
    CHECK(containsDiagnostic(store, "ignoring keybind"));
  }
}

UMBRIEL_TEST(replacingAChordReplacesBothTriggerPhases) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  for (const std::string_view replacement : {
           "{ release = \"overview-close\" }",
           "{ action = \"overview-open\" }",
           "\"overview-open\"",
       }) {
    file.write(
        "[keybinds]\n"
        "\"Mod+Space\" = { action = \"overview-open\", release = \"overview-close\" }\n"
        "\"Mod+space\" = "
        + std::string(replacement)
        + "\n"
    );
    CHECK(store.reload().success);
    CHECK_EQ(store.config().keybinds.size(), size_t{1});
    CHECK_EQ(store.config().keybinds[0].onRelease, replacement.contains("release"));
    CHECK(containsDiagnostic(store, "duplicate keybind"));
  }
}

UMBRIEL_TEST(keybindTableLoadsAllowWhenLocked) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[keybinds]\n"
      "\"XF86AudioRaiseVolume\" = { action = \"spawn volume-up\", allow_when_locked = true }\n"
      "\"XF86AudioLowerVolume\" = \"spawn volume-down\"\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().keybinds.size(), size_t{2});

  bool allowedWhenLocked = false;
  bool defaultsToBlocked = false;
  for (const auto& bind : store.config().keybinds) {
    allowedWhenLocked = allowedWhenLocked || bind.allowWhenLocked;
    defaultsToBlocked = defaultsToBlocked || !bind.allowWhenLocked;
  }
  CHECK(allowedWhenLocked);
  CHECK(defaultsToBlocked);
  CHECK(!containsDiagnostic(store, "allow_when_locked"));
}

UMBRIEL_TEST(keybindTableLoadsAllowWhenInhibited) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[keybinds]\n"
      "\"Mod+Escape\" = { action = \"shortcuts-inhibit-toggle\", allow_when_inhibited = true }\n"
      "\"Mod+Return\" = \"spawn terminal\"\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().keybinds.size(), size_t{2});

  bool allowedWhenInhibited = false;
  bool defaultsToBlocked = false;
  for (const auto& bind : store.config().keybinds) {
    allowedWhenInhibited = allowedWhenInhibited || bind.allowWhenInhibited;
    defaultsToBlocked = defaultsToBlocked || !bind.allowWhenInhibited;
  }
  CHECK(allowedWhenInhibited);
  CHECK(defaultsToBlocked);
  CHECK(!containsDiagnostic(store, "allow_when_inhibited"));
}

UMBRIEL_TEST(keybindTablePreservesWorkspaceReferenceKinds) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[keybinds]\n"
      "\"Mod+2\" = \"workspace-switch --index 2\"\n"
      "\"Mod+Ctrl+2\" = \"workspace-switch 2\"\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().keybinds.size(), size_t{2});
  bool foundPosition = false;
  bool foundNumericName = false;
  for (const auto& bind : store.config().keybinds) {
    const auto* workspace = umbriel::payloadIf<umbriel::WorkspaceArg>(bind);
    if (workspace == nullptr) {
      continue;
    }
    if (const auto* index = std::get_if<umbriel::WorkspaceIndex>(&workspace->reference)) {
      foundPosition = foundPosition || index->value == 2;
    }
    if (const auto* name = std::get_if<umbriel::WorkspaceName>(&workspace->reference)) {
      foundNumericName = foundNumericName || name->value == "2";
    }
  }
  CHECK(foundPosition);
  CHECK(foundNumericName);
}

UMBRIEL_TEST(keybindDiagnosticsDistinguishInvalidArgumentsFromUnknownActions) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(
      "[keybinds]\n"
      "\"Mod+1\" = \"workspace-switch 1 --output DP-1\"\n"
      "\"Mod+Shift+1\" = { release = \"window-move-to-workspace 1 --output DP-1\" }\n"
      "\"Mod+2\" = \"not-an-action\"\n"
      "\"Mod+3\" = \"'workspace-switch' 'unfinished\"\n"
  );
  CHECK(store.reload().success);
  CHECK(store.config().keybinds.empty());
  const auto reportsUsage = [&](std::string_view chord, std::string_view action, std::string_view expectedName) {
    const auto* spec = umbriel::findActionSpec(expectedName);
    if (spec == nullptr) {
      return false;
    }
    const auto usage = spec->usage();
    return std::ranges::any_of(store.diagnostics(), [&](const ConfigDiagnostic& diagnostic) {
      const auto& message = diagnostic.message;
      return message.contains(chord)
          && message.contains(action)
          && message.contains("invalid arguments")
          && message.contains(usage);
    });
  };
  CHECK(reportsUsage("Mod+1", "workspace-switch 1 --output DP-1", "workspace-switch"));
  CHECK(reportsUsage("Mod+Shift+1", "window-move-to-workspace 1 --output DP-1", "window-move-to-workspace"));
  CHECK(reportsUsage("Mod+3", "'workspace-switch' 'unfinished", "workspace-switch"));
  CHECK(containsDiagnostic(store, "unknown action 'not-an-action'"));
}

UMBRIEL_TEST(keybindTableLoadsCooldown) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[keybinds]\n\"Mod+Return\" = { action = \"spawn terminal\", cooldown_ms = 150 }\n");
  CHECK(store.reload().success);
  CHECK(std::ranges::any_of(store.config().keybinds, [](const auto& bind) { return bind.cooldownMs == 150; }));
  CHECK(!containsDiagnostic(store, "cooldown_ms"));

  file.write("[keybinds]\n\"Mod+Return\" = { action = \"spawn terminal\", cooldown_ms = 3600001 }\n");
  CHECK(store.reload().success);
  CHECK(std::ranges::any_of(store.config().keybinds, [](const auto& bind) { return bind.cooldownMs == 3600000; }));
  CHECK(containsDiagnostic(store, "cooldown_ms = 3600001 out of range, clamped to 3600000"));
}

UMBRIEL_TEST(keybindTableLoadsPostActionSubmaps) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[keybinds]\n"
      "\"submap[outer],1\" = { action = \"workspace-switch 2\", submap = \"reset\" }\n"
      "\"submap[outer],2\" = { action = \"workspace-switch 3\", submap = \"inner\", repeat = true }\n"
      "\"submap[outer],3\" = { action = \"workspace-switch 4\", repeat = true }\n"
  );
  CHECK(store.reload().success);

  bool resets = false;
  bool entersInner = false;
  bool remainsPersistent = false;
  for (const auto& bind : store.config().keybinds) {
    if (!bind.submapAfter.has_value()) {
      remainsPersistent = remainsPersistent || (bind.submap == "outer" && bind.repeat);
      continue;
    }
    CHECK(!bind.repeat);
    resets = resets || umbriel::isSubmapReset(*bind.submapAfter);
    entersInner = entersInner || bind.submapAfter->name == "inner";
  }
  CHECK(resets);
  CHECK(entersInner);
  CHECK(remainsPersistent);
  CHECK(!containsDiagnostic(store, "submap"));

  file.write(
      "[keybinds]\n"
      "\"submap[outer],1\" = { action = \"workspace-switch 2\", submap = \"\" }\n"
      "\"submap[outer],2\" = { action = \"workspace-switch 3\", submap = \"disable\" }\n"
      "\"submap[outer],3\" = { action = \"workspace-switch 4\", submap = \"invalid]name\" }\n"
  );
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "submap must be a non-empty name"));
  CHECK(std::ranges::none_of(store.config().keybinds, [](const auto& bind) { return bind.submap == "outer"; }));
}

UMBRIEL_TEST(hotCornersLoadActionsAndValidate) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[hot_corners.top_left]\nenabled = true\ndelay_ms = 750\naction = \"overview-open\"\n"
      "[hot_corners.bottom_right]\nenabled = true\ndelay_ms = 125\naction = \"spawn notify-send corner\"\n"
  );
  CHECK(store.reload().success);
  CHECK(store.config().hotCorners.corners[0].enabled);
  CHECK_EQ(store.config().hotCorners.corners[0].delayMs, 750);
  CHECK(store.config().hotCorners.corners[0].action.has_value());
  CHECK(
      store.config().hotCorners.corners[0].action
      && store.config().hotCorners.corners[0].action->action == umbriel::KeybindAction::OverviewOpen
  );
  CHECK(!store.config().hotCorners.corners[1].enabled);
  CHECK(!store.config().hotCorners.corners[2].enabled);
  CHECK(store.config().hotCorners.corners[3].enabled);
  CHECK_EQ(store.config().hotCorners.corners[3].delayMs, 125);
  CHECK(store.config().hotCorners.corners[3].action.has_value());
  CHECK(
      store.config().hotCorners.corners[3].action
      && store.config().hotCorners.corners[3].action->action == umbriel::KeybindAction::Spawn
  );

  file.write("[hot_corners.top_right]\nenabled = true\ndelay_ms = -1\naction = \"not-an-action\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().hotCorners.corners[1].delayMs, 0);
  CHECK(!store.config().hotCorners.corners[1].action.has_value());
  CHECK(containsDiagnostic(store, "invalid hot_corners.top_right.action \"not-an-action\""));
  CHECK(containsDiagnostic(store, "hot_corners.top_right.delay_ms = -1"));
}

UMBRIEL_TEST(hotEdgesLoadActionsAndValidate) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("");
  CHECK(store.reload().success);
  for (const auto& edge : store.config().hotEdges.edges) {
    CHECK(!edge.enabled);
    CHECK_EQ(edge.resistancePx, 300);
    CHECK(!edge.action.has_value());
    CHECK(!edge.overview);
  }

  file.write(
      "[hot_edges.left]\nenabled = true\nresistance_px = 450\naction = \"window-focus-left\"\n"
      "[hot_edges.bottom]\nenabled = true\nresistance_px = 65535\naction = \"overview-open\"\noverview = true\n"
  );
  CHECK(store.reload().success);
  const auto& edges = store.config().hotEdges.edges;
  CHECK(edges[0].enabled);
  CHECK_EQ(edges[0].resistancePx, 450);
  CHECK(edges[0].action && edges[0].action->action == umbriel::KeybindAction::WindowFocusLeft);
  CHECK(!edges[0].overview);
  CHECK(!edges[1].enabled);
  CHECK(!edges[2].enabled);
  CHECK(edges[3].enabled);
  CHECK_EQ(edges[3].resistancePx, 65535);
  CHECK(edges[3].action && edges[3].action->action == umbriel::KeybindAction::OverviewOpen);
  CHECK(edges[3].overview);

  file.write(
      "[hot_edges.right]\nenabled = true\nresistance_px = 0\naction = \"not-an-action\"\n"
      "[hot_edges.top]\nresistance_px = 65536\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().hotEdges.edges[1].resistancePx, 1);
  CHECK(!store.config().hotEdges.edges[1].action.has_value());
  CHECK_EQ(store.config().hotEdges.edges[2].resistancePx, 65535);
  CHECK(containsDiagnostic(store, "invalid hot_edges.right.action \"not-an-action\""));
  CHECK(containsDiagnostic(store, "hot_edges.right.resistance_px = 0"));
  CHECK(containsDiagnostic(store, "hot_edges.top.resistance_px = 65536"));
}

UMBRIEL_TEST(implicitScratchpadHotCornersAcceptOnlyTheDefaultTarget) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(R"(
[hot_corners.top_left]
enabled = true
action = "scratchpad-toggle"

[hot_corners.top_right]
enabled = true
action = "window-move-to-scratchpad default"

[hot_corners.bottom_left]
enabled = true
action = "scratchpad-focus-next missing"
)");
  CHECK(store.reload().success);

  const auto& corners = store.config().hotCorners.corners;
  CHECK(corners[0].action.has_value());
  CHECK(corners[1].action.has_value());
  CHECK(!corners[2].action.has_value());
  const auto* bare = corners[0].action ? umbriel::payloadIf<umbriel::ScratchpadArg>(*corners[0].action) : nullptr;
  const auto* explicitDefault =
      corners[1].action ? umbriel::payloadIf<umbriel::ScratchpadArg>(*corners[1].action) : nullptr;
  CHECK(bare != nullptr);
  CHECK(bare != nullptr && bare->name.empty());
  CHECK(explicitDefault != nullptr);
  CHECK(explicitDefault != nullptr && explicitDefault->name == "default");
  CHECK(containsDiagnostic(store, "ignoring hot_corners.bottom_left.action (unknown scratchpad 'missing')"));
}

UMBRIEL_TEST(namedScratchpadHotCornersRequireAConfiguredName) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(R"(
[[scratchpad]]
name = "term"

[hot_corners.top_left]
enabled = true
action = "scratchpad-toggle"

[hot_corners.top_right]
enabled = true
action = "window-toggle-scratchpad term"

[hot_corners.bottom_left]
enabled = true
action = "window-restore-from-scratchpad missing"
)");
  CHECK(store.reload().success);

  const auto& corners = store.config().hotCorners.corners;
  CHECK(!corners[0].action.has_value());
  CHECK(corners[1].action.has_value());
  CHECK(!corners[2].action.has_value());
  const auto* configured = corners[1].action ? umbriel::payloadIf<umbriel::ScratchpadArg>(*corners[1].action) : nullptr;
  CHECK(configured != nullptr);
  CHECK(configured != nullptr && configured->name == "term");
  CHECK(containsDiagnostic(store, "ignoring hot_corners.top_left.action (scratchpad name required)"));
  CHECK(containsDiagnostic(store, "ignoring hot_corners.bottom_left.action (unknown scratchpad 'missing')"));
}

UMBRIEL_TEST(overviewSpreadConfigurationLoadsIndependently) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(R"(
[overview]
titles = false
close_buttons = false
[overview.spread]
all_workspaces = false
all_outputs = false
workspace_strip = false
strip_size = 1.75
show_app_icon = true
)");
  CHECK(store.reload().success);
  const auto& spread = store.config().overview.spread;
  CHECK(!spread.allWorkspaces && !spread.allOutputs);
  CHECK(!spread.workspaceStrip);
  CHECK_NEAR(spread.stripSize, 1.75, 1e-9);
  CHECK(spread.showAppIcon);
  CHECK(!store.config().overview.titles);
  CHECK(!store.config().overview.closeButtons);

  // The spread reuses the workspace overview's dim, blur, wallpaper, and timing settings.
  file.write(R"(
[overview.spread]
dim = 0.5
)");
  static_cast<void>(store.reload());
  CHECK(containsDiagnostic(store, "unknown key overview.spread.dim"));
}

UMBRIEL_TEST(windowSwitcherRejectsUnknownStylesWithoutDroppingScope) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(R"(
[overview.switcher]
style = "tiles"
show_all_outputs = false
current_workspace_only = true
)");
  static_cast<void>(store.reload());
  CHECK(containsDiagnostic(store, "ignoring overview.switcher.style"));
  CHECK(!store.config().overview.switcher.showAllOutputs);
  CHECK(store.config().overview.switcher.currentWorkspaceOnly);
}

UMBRIEL_TEST(overviewBackgroundBlurLoads) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[overview]\nbackground_blur = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().overview.backgroundBlur);
}

UMBRIEL_TEST(overviewScrollFactorLoadsIndependently) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[overview]\nscroll_factor_horizontal = 0.7\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().overview.scrollFactorHorizontal, 0.7);
  CHECK_EQ(store.config().overview.scrollFactorVertical, 1.0);
  file.write("[overview]\nscroll_factor_horizontal = 1.2\nscroll_factor_vertical = 0.8\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().overview.scrollFactorHorizontal, 1.2);
  CHECK_EQ(store.config().overview.scrollFactorVertical, 0.8);
  file.write("[overview]\nzoom = 0.5\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().overview.scrollFactorHorizontal, 1.0);
  CHECK_EQ(store.config().overview.scrollFactorVertical, 1.0);
}

UMBRIEL_TEST(touchpadScrollFactorLoadsAsScalarOrTable) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[input.touchpad]\nscroll_factor = 1.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.touchpad.scrollFactor.has_value());
  CHECK_EQ(store.config().input.touchpad.scrollFactor->horizontal, (1.5));
  CHECK_EQ(store.config().input.touchpad.scrollFactor->vertical, (1.5));
  file.write("[input.touchpad]\nscroll_factor = { horizontal = 0.7 }\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.touchpad.scrollFactor->horizontal, (0.7));
  CHECK(!store.config().input.touchpad.scrollFactor->vertical.has_value());
  file.write("[input.touchpad]\nscroll_factor = { horizontal = 1.2, vertical = 0.8 }\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.touchpad.scrollFactor->horizontal, (1.2));
  CHECK_EQ(store.config().input.touchpad.scrollFactor->vertical, (0.8));
  file.write("[input.touchpad]\ntap = true\n");
  CHECK(store.reload().success);
  CHECK(!store.config().input.touchpad.scrollFactor.has_value());
  file.write("[input.touchpad]\nscroll_factor = \"fast\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().input.touchpad.scrollFactor.has_value());
  file.write("[input.mouse]\nscroll_factor = { vertical = 2.0 }\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.mouse.scrollFactor->vertical, (2.0));
  CHECK(!store.config().input.mouse.scrollFactor->horizontal.has_value());
}

UMBRIEL_TEST(overviewWorkspaceCurveLoadsAndFallsBackToItsSpring) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[animation.overview]\nworkspace_curve = \"easeout\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().animation.overview.workspaceCurve.easing == umbriel::Easing::EaseOutCubic);
  file.write("[animation.overview]\nworkspace_curve = \"spring:0.6,120\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().animation.overview.workspaceCurve.easing == umbriel::Easing::Spring);
  CHECK_EQ(store.config().animation.overview.workspaceCurve.spring.damping, 0.6);
  CHECK_EQ(store.config().animation.overview.workspaceCurve.spring.stiffness, 120.0);
  file.write("[animation.overview]\nduration_ms = 300\n");
  CHECK(store.reload().success);
  CHECK(store.config().animation.overview.workspaceCurve.easing == umbriel::Easing::Spring);
  CHECK_EQ(store.config().animation.overview.workspaceCurve.spring.stiffness, 1000.0);
}

UMBRIEL_TEST(durationBesideASpringCurveIsReportedAsInert) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  // A spring derives its own length, so the duration next to it reaches nothing and must not look honoured.
  file.write("[animation.windows_in]\nduration_ms = 200\ncurve = \"spring:1,1000\"\n");
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "animation.windows_in.duration_ms has no effect"));

  // The same duration with a duration-based curve is honoured and silent.
  file.write("[animation.windows_in]\nduration_ms = 200\ncurve = \"easeout\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().animation.windowsIn.durationMs, 200);
  CHECK(!containsDiagnostic(store, "has no effect"));

  // A shared spring curve makes every event derive its length, which leaves the shared duration inert too.
  file.write("[animation]\nduration_ms = 200\ncurve = \"spring:1,1000\"\n");
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "animation.duration_ms has no effect"));

  // One duration-based event is enough for the shared duration to reach something.
  file.write(
      "[animation]\nduration_ms = 200\ncurve = \"spring:1,1000\"\n\n[animation.workspaces]\ncurve = \"easeout\"\n"
  );
  CHECK(store.reload().success);
  CHECK(!containsDiagnostic(store, "animation.duration_ms has no effect"));
  CHECK_EQ(store.config().animation.workspaces.durationMs, 200);
}

UMBRIEL_TEST(workspaceRevealRequiresAnAnimationShader) {
  const TempConfigTree tree;
  tree.write("wipe.glsl", "vec4 animation(vec2 uv) { return umbriel_sample(uv); }");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  const std::string preset = "[effects.preset.wipe]\nkind = \"animation\"\nshader = \"wipe.glsl\"\n";
  tree.write("config.toml", preset + "[animation.workspaces]\nstyle = \"reveal\"\neffect = \"wipe\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().animation.workspaces.style == umbriel::WorkspaceAnimationStyle::Reveal);
  CHECK(!containsDiagnostic(store, "animation.workspaces"));

  for (const std::string& config : std::array<std::string, 4>{
           std::string("[animation.workspaces]\nstyle = \"reveal\"\n"),
           "[animation.workspaces]\nstyle = \"reveal\"\neffect = \"missing\"\n",
           "[effects.preset.wipe]\nkind = \"border\"\nshader = \"wipe.glsl\"\n"
           "[animation.workspaces]\nstyle = \"reveal\"\neffect = \"wipe\"\n",
           "[effects.preset.wipe]\nkind = \"animation\"\n"
           "[animation.workspaces]\nstyle = \"reveal\"\neffect = \"wipe\"\n",
       }) {
    tree.write("config.toml", config);
    static_cast<void>(store.reload());
    CHECK(containsDiagnostic(store, "reveal requires an animation preset with a shader"));
    CHECK(store.config().animation.workspaces.style == umbriel::WorkspaceAnimationStyle::Slide);
  }
  tree.write("config.toml", "[animation.workspaces]\nstyle = \"invalid\"\n");
  static_cast<void>(store.reload());
  CHECK(containsDiagnostic(store, "animation.workspaces.style"));
  CHECK(!containsDiagnostic(store, "unknown key"));
  tree.write("config.toml", "[animation.workspaces]\n");
  CHECK(store.reload().success);
  CHECK(store.config().animation.workspaces.style == umbriel::WorkspaceAnimationStyle::Slide);
}

UMBRIEL_TEST(overviewWorkspaceWallpaperLoads) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[overview]\nzoom = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().overview.workspaceWallpaper);

  file.write("[overview]\nworkspace_wallpaper = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().overview.workspaceWallpaper);
}

// Off by default so selecting from the overview keeps honoring layout.scrolling.center_focused.
UMBRIEL_TEST(centerOnOverviewSelectLoads) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[layout.scrolling]\ncenter_focused = \"never\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().layout.scrolling.centerOnOverviewSelect);

  file.write(R"([layout.scrolling]
center_on_overview_select = true

[[workspace]]
name = "dev"

[workspace.layout.scrolling]
center_on_overview_select = false
)");
  CHECK(store.reload().success);
  CHECK(store.config().layout.scrolling.centerOnOverviewSelect);
  CHECK(store.config().workspaceRules[0].layout.scrolling.centerOnOverviewSelect == false);
}

UMBRIEL_TEST(overviewShortcutConfigurationLoads) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[overview]\nshortcuts = false\nshortcut_keys = \"asdf\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().overview.shortcuts);
  CHECK_EQ(store.config().overview.shortcutKeys, std::string{"asdf"});
}

UMBRIEL_TEST(overviewShortcutKeysRejectInvalidValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[overview]\nshortcut_keys = \"a\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().overview.shortcutKeys, std::string{"1234567890"});
  CHECK(containsDiagnostic(store, "expected at least 2 characters"));

  file.write("[overview]\nshortcut_keys = \"aA\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().overview.shortcutKeys, std::string{"1234567890"});
  CHECK(containsDiagnostic(store, "duplicate key"));

  file.write("[overview]\nshortcut_keys = \"a b\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().overview.shortcutKeys, std::string{"1234567890"});
  CHECK(containsDiagnostic(store, "invalid character 0x20"));

  file.write("[overview]\nshortcut_keys = 12\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().overview.shortcutKeys, std::string{"1234567890"});
  CHECK(containsDiagnostic(store, "expected string"));
}

UMBRIEL_TEST(colorsSectionOwnsEveryColor) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[colors]\ninsert_hint = \"#11223344\"\nbackdrop = \"#55667788\"\nshadow = \"#99AABBCC\"\n"
      "[colors.border]\nfocused = \"#01020304\"\nunfocused = \"#05060708\"\nouter = \"#11121314\"\n"
      "[colors.overview]\nbackground_tint = \"#15161718\"\nworkspace_background = \"#191A1B1C\"\n"
      "badge = \"#12345678\"\n"
  );
  CHECK(store.reload().success);
  const auto& colors = store.config().colors;
  CHECK_EQ(colors.insertHint[0], 17.0F / 255.0F);
  CHECK_EQ(colors.backdrop[1], 102.0F / 255.0F);
  CHECK_EQ(colors.shadow[3], 204.0F / 255.0F);
  CHECK_EQ(colors.border.focused[3], 4.0F / 255.0F);
  CHECK_EQ(colors.border.unfocused[0], 5.0F / 255.0F);
  CHECK_EQ(colors.border.outer[0], 17.0F / 255.0F);
  CHECK_EQ(colors.overview.backgroundTint[1], 22.0F / 255.0F);
  CHECK_EQ(colors.overview.workspaceBackground[2], 27.0F / 255.0F);
  CHECK_EQ(colors.overview.badge[0], 18.0F / 255.0F);
  CHECK_EQ(colors.overview.badge[3], 120.0F / 255.0F);
  CHECK(!colors.overview.shadow.has_value());

  file.write("[colors.overview]\nshadow = \"#20406080\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().colors.overview.shadow.has_value());
  CHECK_EQ((*store.config().colors.overview.shadow)[0], 32.0F / 255.0F);
  CHECK_EQ((*store.config().colors.overview.shadow)[1], 64.0F / 255.0F);
  CHECK_EQ((*store.config().colors.overview.shadow)[2], 96.0F / 255.0F);
  CHECK_EQ((*store.config().colors.overview.shadow)[3], 128.0F / 255.0F);
}

// Per-window border colors override the global [colors.border] defaults and are read from window rules.
UMBRIEL_TEST(windowRuleBorderColorsLoad) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[[window_rule]]\nmatch.is_scratchpad = true\n"
      "border_color_focused = \"#E5C07BFF\"\nborder_color_unfocused = \"#5C4A2AFF\"\n"
      "border_color_outer = \"#2A2010FF\"\n"
      "[[window_rule]]\nmatch.app_id = \"^foot$\"\nborder_color_focused = \"#FF6B6BFF\"\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{2});

  const auto& scratchpad = store.config().windowRules[0];
  CHECK(scratchpad.matchScratchpad && *scratchpad.matchScratchpad);
  CHECK(scratchpad.borderColorFocused && (*scratchpad.borderColorFocused)[0] == 229.0F / 255.0F);
  CHECK(scratchpad.borderColorFocused && (*scratchpad.borderColorFocused)[3] == 1.0F);
  CHECK(scratchpad.borderColorUnfocused && (*scratchpad.borderColorUnfocused)[1] == 74.0F / 255.0F);
  CHECK(scratchpad.borderColorOuter && (*scratchpad.borderColorOuter)[2] == 16.0F / 255.0F);
  CHECK(!containsDiagnostic(store, "unknown key window_rule.border_color_outer"));

  // Each key is independent: a rule that sets only some of them leaves the rest unset.
  const auto& foot = store.config().windowRules[1];
  CHECK(foot.borderColorFocused && (*foot.borderColorFocused)[0] == 1.0F);
  CHECK(!foot.borderColorUnfocused);
  CHECK(!foot.borderColorOuter);

  // A non-color value is rejected on the same keys.
  file.write("[[window_rule]]\nborder_color_focused = 12\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].borderColorFocused);
}

UMBRIEL_TEST(windowRuleTitleBarColorsLoad) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[[window_rule]]\nmatch.app_id = \"^foot$\"\n"
      "title_bar_background = \"#FF0000FF\"\n"
      "title_bar_background_unfocused = \"#00FF00FF\"\n"
      "title_bar_text = \"#0000FFFF\"\n"
      "title_bar_text_unfocused = \"#102030FF\"\n"
      "title_bar_close = \"#405060FF\"\n"
      "title_bar_close_glyph = \"#708090FF\"\n"
      "title_bar_close_glyph_hover = \"#A0B0C0FF\"\n"
      "title_bar_maximize = \"#111111FF\"\n"
      "title_bar_maximize_glyph = \"#222222FF\"\n"
      "title_bar_maximize_glyph_hover = \"#333333FF\"\n"
      "title_bar_minimize = \"#444444FF\"\n"
      "title_bar_minimize_glyph = \"#555555FF\"\n"
      "title_bar_minimize_glyph_hover = \"#666666FF\"\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto& rule = store.config().windowRules[0];
  CHECK(rule.titleBarBackground && (*rule.titleBarBackground)[0] == 1.0F);
  CHECK(rule.titleBarBackgroundUnfocused && (*rule.titleBarBackgroundUnfocused)[1] == 1.0F);
  CHECK(rule.titleBarText && (*rule.titleBarText)[2] == 1.0F);
  CHECK(rule.titleBarTextUnfocused.has_value());
  CHECK(rule.titleBarClose.has_value());
  CHECK(rule.titleBarCloseGlyph.has_value());
  CHECK(rule.titleBarCloseGlyphHover.has_value());
  CHECK(rule.titleBarMaximize.has_value());
  CHECK(rule.titleBarMaximizeGlyph.has_value());
  CHECK(rule.titleBarMaximizeGlyphHover.has_value());
  CHECK(rule.titleBarMinimize.has_value());
  CHECK(rule.titleBarMinimizeGlyph.has_value());
  CHECK(rule.titleBarMinimizeGlyphHover.has_value());

  file.write("[[window_rule]]\ntitle_bar_background = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].titleBarBackground);
}

UMBRIEL_TEST(windowRuleAppearanceOverridesLoad) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[[window_rule]]\nmatch.app_id = \"^foot$\"\n"
      "title_bar_height = 40\n"
      "title_bar_font = \"monospace 11\"\n"
      "title_bar_title_align = \"center\"\n"
      "title_bar_button_position = \"left\"\n"
      "title_bar_button_corner_radius = 4\n"
      "title_bar_button_size = 18\n"
      "title_bar_button_gap = 6\n"
      "title_bar_button_padding = 10\n"
      "title_bar_button_glyph = \"always\"\n"
      "title_bar_button_glyph_size = 10\n"
      "title_bar_button_glyph_stroke = 1.5\n"
      "title_bar_button_background = false\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto& rule = store.config().windowRules[0];
  CHECK(rule.titleBarHeight && *rule.titleBarHeight == 40);
  CHECK(rule.titleBarFont && *rule.titleBarFont == "monospace 11");
  CHECK(rule.titleBarTitleAlign && *rule.titleBarTitleAlign == umbriel::TitleAlign::Center);
  CHECK(rule.titleBarButtonPosition && *rule.titleBarButtonPosition == umbriel::TitleBarButtonSide::Left);
  CHECK(rule.titleBarButtonCornerRadius && *rule.titleBarButtonCornerRadius == 4);
  CHECK(rule.titleBarButtonSize && *rule.titleBarButtonSize == 18);
  CHECK(rule.titleBarButtonGap && *rule.titleBarButtonGap == 6);
  CHECK(rule.titleBarButtonPadding && *rule.titleBarButtonPadding == 10);
  CHECK(rule.titleBarButtonGlyph && *rule.titleBarButtonGlyph == umbriel::TitleBarButtonGlyph::Always);
  CHECK(rule.titleBarButtonGlyphSize && *rule.titleBarButtonGlyphSize == 10);
  CHECK(rule.titleBarButtonGlyphStroke && *rule.titleBarButtonGlyphStroke == 1.5);
  CHECK(rule.titleBarButtonBackground && !*rule.titleBarButtonBackground);
}

// Colors are recognized only inside [colors]; anywhere else they are ordinary
// unknown keys.
UMBRIEL_TEST(colorKeysOutsideTheColorsSectionAreUnknown) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  const umbriel::Config defaults;
  file.write("[appearance]\nborder_focused = \"#FFFFFFFF\"\nbackdrop_color = \"#000000FF\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().colors.border.focused[0], defaults.colors.border.focused[0]);
  CHECK(containsDiagnostic(store, "appearance.border_focused"));
  CHECK(containsDiagnostic(store, "appearance.backdrop_color"));

  file.write("[overview]\nbadge_color = \"#FFFFFFFF\"\nworkspace_background = \"#FFFFFFFF\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().colors.overview.badge[0], defaults.colors.overview.badge[0]);
  CHECK(containsDiagnostic(store, "overview.badge_color"));
  CHECK(containsDiagnostic(store, "overview.workspace_background"));
}

UMBRIEL_TEST(colorsRejectInvalidValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::Config defaults;

  file.write("[colors.overview]\nbadge = \"not-a-color\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().colors.overview.badge[0], defaults.colors.overview.badge[0]);
  CHECK(containsDiagnostic(store, "colors.overview.badge (invalid color"));
}

UMBRIEL_TEST(cornerRadiusClampsToItsRange) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[appearance]\ncorner_radius = 64\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.cornerRadius, 64);
  CHECK(!containsDiagnostic(store, "corner_radius"));

  file.write("[appearance]\ncorner_radius = 500\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.cornerRadius, 100);
  CHECK(containsDiagnostic(store, "appearance.corner_radius = 500 out of range, clamped to 100"));
}

UMBRIEL_TEST(x11InputAllowLoadsAndDefaultsDisabled) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[input]\nx11_input_allow = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.x11InputAllow);

  file.write("[input]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().input.x11InputAllow);
}

UMBRIEL_TEST(middleClickPasteLoadsAndDefaultsEnabled) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[input]\nmiddle_click_paste = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().input.middleClickPaste);

  file.write("[input]\nmiddle_click_paste = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.middleClickPaste);

  file.write("[input]\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.middleClickPaste);
}

UMBRIEL_TEST(windowDragToggleReadsItsVocabularyAndDefaultsOff) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[input]\nwindow_drag_toggle = \"floating\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.windowDragToggle == WindowDragToggle::Floating);
  CHECK(!containsDiagnostic(store, "unknown key input.window_drag_toggle"));

  file.write("[input]\nwindow_drag_toggle = \"pinned\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.windowDragToggle == WindowDragToggle::Pinned);

  file.write("[input]\nwindow_drag_toggle = \"none\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.windowDragToggle == WindowDragToggle::None);

  file.write("[input]\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.windowDragToggle == WindowDragToggle::None);

  file.write("[input]\nwindow_drag_toggle = \"maximized\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.windowDragToggle == WindowDragToggle::None);
  CHECK(containsDiagnostic(store, "ignoring input.window_drag_toggle"));
}

UMBRIEL_TEST(modRightDoubleClickReadsItsVocabularyAndDefaultsOff) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[input]\nmod_right_double_click = \"maximize\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.modRightDoubleClick == ModRightDoubleClick::Maximize);
  CHECK(!containsDiagnostic(store, "unknown key input.mod_right_double_click"));

  file.write("[input]\nmod_right_double_click = \"none\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.modRightDoubleClick == ModRightDoubleClick::None);

  file.write("[input]\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.modRightDoubleClick == ModRightDoubleClick::None);

  file.write("[input]\nmod_right_double_click = \"toggle\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.modRightDoubleClick == ModRightDoubleClick::None);
  CHECK(containsDiagnostic(store, "ignoring input.mod_right_double_click"));
}

UMBRIEL_TEST(hoverRaisesLoadsAndDefaultsEnabled) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[input.focus]\nhover_raises = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().input.focus.hoverRaises);
  CHECK(!containsDiagnostic(store, "unknown key input.focus.hover_raises"));

  file.write("[input.focus]\nhover_raises = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.focus.hoverRaises);

  file.write("[input.focus]\n");
  CHECK(store.reload().success);
  CHECK(store.config().input.focus.hoverRaises);
}

UMBRIEL_TEST(hoverRaiseDelayLoadsAndDefaultsImmediate) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[input.focus]\nhover_raise_delay_ms = 500\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.focus.hoverRaiseDelayMs, 500);
  CHECK(!containsDiagnostic(store, "unknown key input.focus.hover_raise_delay_ms"));

  file.write("[input.focus]\nhover_raise_delay_ms = -1\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.focus.hoverRaiseDelayMs, 0);
  CHECK(containsDiagnostic(store, "input.focus.hover_raise_delay_ms = -1 out of range"));

  file.write("[input.focus]\nhover_raise_delay_ms = 10001\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.focus.hoverRaiseDelayMs, 10000);
  CHECK(containsDiagnostic(store, "input.focus.hover_raise_delay_ms = 10001 out of range"));

  file.write("[input.focus]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.focus.hoverRaiseDelayMs, 0);
}

UMBRIEL_TEST(outputNamesDifferingOnlyByCaseAreRejectedAsDuplicates) {
  const TempConfig file;
  file.write(R"(
[output.DP-1]
scale = 1.5

[output.dp-1]
scale = 2.0
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(containsDiagnostic(store, "duplicate output section"));
}

UMBRIEL_TEST(outputVrrPolicyLoadsAndDefaultsDisabled) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\nvrr = \"fullscreen\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].vrr == VrrMode::Fullscreen);

  file.write("[output.DP-1]\nvrr = \"always\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].vrr == VrrMode::Always);

  file.write("[output.DP-1]\nvrr = \"fullscreen_any\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].vrr == VrrMode::FullscreenAny);

  file.write("[output.DP-1]\nvrr = \"disabled\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].vrr == VrrMode::Disabled);

  file.write("[output.DP-1]\nvrr = \"sometimes\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].vrr == VrrMode::Disabled);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.vrr"));

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].vrr == VrrMode::Disabled);
}

UMBRIEL_TEST(outputTearingPermissionLoadsAndDefaultsDisabled) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\ntearing = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].allowTearing);

  file.write("[output.DP-1]\ntearing = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].allowTearing);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].allowTearing);

  file.write("[output.DP-1]\ntearing = \"yes\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].allowTearing);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.tearing (expected boolean)"));
}

UMBRIEL_TEST(outputDirectScanoutPolicyLoadsAndDefaultsEnabled) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\ndirect_scanout = false\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(!store.config().outputs[0].directScanout);

  file.write("[output.DP-1]\ndirect_scanout = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].directScanout);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].directScanout);

  file.write("[output.DP-1]\ndirect_scanout = \"no\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].directScanout);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.direct_scanout (expected boolean)"));
}

UMBRIEL_TEST(outputHdrPolicyAndSdrWhiteLoad) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\nhdr = \"on\"\nsdr_white = 300\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].hdr == HdrMode::On);
  CHECK_EQ(store.config().outputs[0].sdrWhite, 300.0F);

  file.write("[output.DP-1]\nhdr = \"off\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].hdr == HdrMode::Off);
  CHECK_EQ(store.config().outputs[0].sdrWhite, 203.0F);

  file.write("[output.DP-1]\nhdr = \"auto\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].hdr == HdrMode::Auto);
  CHECK_EQ(store.config().outputs[0].sdrWhite, 203.0F);

  file.write("[output.DP-1]\nhdr = \"fullscreen\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].hdr == HdrMode::Fullscreen);
  CHECK_EQ(store.config().outputs[0].sdrWhite, 203.0F);

  file.write("[output.DP-1]\nhdr = \"sometimes\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].hdr == HdrMode::Off);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.hdr"));
}

UMBRIEL_TEST(outputSdrTransferLoadsAndResetsToGamma22) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Gamma22);

  file.write("[output.DP-1]\nsdr_transfer = \"srgb\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Srgb);
  CHECK(!containsDiagnostic(store, "output.DP-1.sdr_transfer"));

  file.write("[output.DP-1]\nsdr_transfer = \"gamma22\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Gamma22);
  CHECK(!containsDiagnostic(store, "output.DP-1.sdr_transfer"));

  file.write("[output.DP-1]\nsdr_transfer = \"srgb\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Srgb);
  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Gamma22);

  file.write("[output.DP-1]\nsdr_transfer = \"srgb\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Srgb);
  file.write("");
  CHECK(store.reload().success);
  CHECK(store.config().outputs.empty());
  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Gamma22);
}

UMBRIEL_TEST(outputSdrTransferRejectsInvalidValuesWithoutUnknownKeyWarnings) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  for (const char* value : {"true", "1", "1.0", "[]", "{}", "\"gamma2.2\"", "\"sRGB\"", "\"linear\""}) {
    file.write("[output.DP-1]\nsdr_transfer = \"srgb\"\n");
    CHECK(store.reload().success);
    CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Srgb);

    file.write("[output.DP-1]\nhdr = \"on\"\nsdr_transfer = " + std::string(value) + "\n");
    CHECK(store.reload().success);
    CHECK_EQ(store.config().outputs.size(), size_t{1});
    CHECK(store.config().outputs[0].hdr == HdrMode::On);
    CHECK(store.config().outputs[0].sdrTransfer == SdrTransfer::Gamma22);
    CHECK(containsDiagnostic(store, "ignoring output.DP-1.sdr_transfer"));
    CHECK(containsDiagnostic(store, "expected \"gamma22\" or \"srgb\""));
    CHECK(!containsDiagnostic(store, "unknown key"));
  }
}

UMBRIEL_TEST(outputColorProfileLoadsDefaultsEdidAndPaths) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"none"});

  file.write("[output.DP-1]\ncolor_profile = \"edid\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"edid"});
  CHECK(!containsDiagnostic(store, "output.DP-1.color_profile"));

  // A readable path is accepted as data; the parser never parses it as an ICC profile.
  const std::filesystem::path profilePath = file.path().string() + ".icc";
  {
    std::ofstream profile(profilePath);
    profile << "not an ICC profile";
  }
  file.write("[output.DP-1]\ncolor_profile = \"" + profilePath.string() + "\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, profilePath.string());
  CHECK(store.config().outputs[0].colorProfileMtime != 0);
  CHECK(!containsDiagnostic(store, "output.DP-1.color_profile"));
  std::filesystem::remove(profilePath);

  file.write("[output.DP-1]\ncolor_profile = 3\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"none"});
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.color_profile"));
}

UMBRIEL_TEST(outputColorProfileUnavailablePathsFallBackToEdid) {
  const TempConfigTree tree;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);

  tree.write("config.toml", "[output.DP-1]\ncolor_profile = \"missing.icc\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"edid"});
  CHECK(containsDiagnostic(store, "output.DP-1.color_profile"));

  tree.write("config.toml", "[output.DP-1]\ncolor_profile = \".\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"edid"});
  CHECK(containsDiagnostic(store, "output.DP-1.color_profile"));

  // A FIFO is not a profile, and reading one may never complete.
  const std::filesystem::path fifo = tree.path("pipe.icc");
  mkfifo(fifo.c_str(), 0600);
  tree.write("config.toml", "[output.DP-1]\ncolor_profile = \"pipe.icc\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"edid"});
  CHECK(containsDiagnostic(store, "output.DP-1.color_profile"));
  std::filesystem::remove(fifo);
}

UMBRIEL_TEST(outputColorProfileResolvesRelativeAndHomePaths) {
  const TempConfigTree tree;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("sub/config.toml"), true);

  tree.write("sub/panel.icc", "not an ICC profile");
  tree.write("sub/config.toml", "[output.DP-1]\ncolor_profile = \"panel.icc\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, tree.path("sub/panel.icc").string());
  CHECK(!containsDiagnostic(store, "output.DP-1.color_profile"));

  // Tilde expansion mirrors include paths: "~" and "~/" resolve against $HOME.
  const ScopedEnvironment home("HOME", tree.path("home").string());
  tree.write("home/panel.icc", "not an ICC profile");
  tree.write("sub/config.toml", "[output.DP-1]\ncolor_profile = \"~/panel.icc\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, tree.path("home/panel.icc").string());
  CHECK(!containsDiagnostic(store, "output.DP-1.color_profile"));
}

UMBRIEL_TEST(outputColorProfileRejectsEmptyAndNulValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\ncolor_profile = \"\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"none"});
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.color_profile"));

  file.write("[output.DP-1]\ncolor_profile = \"panel\\u0000.icc\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"none"});
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.color_profile"));
}

UMBRIEL_TEST(outputColorProfileReservesTheEdidKeyword) {
  const TempConfigTree tree;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);

  // A file literally named "edid" is shadowed by the keyword; "./edid" names the file.
  tree.write("edid", "not an ICC profile");
  tree.write("config.toml", "[output.DP-1]\ncolor_profile = \"edid\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, std::string{"edid"});
  CHECK(!containsDiagnostic(store, "output.DP-1.color_profile"));

  tree.write("config.toml", "[output.DP-1]\ncolor_profile = \"./edid\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].colorProfile, tree.path("edid").string());
  CHECK(!containsDiagnostic(store, "output.DP-1.color_profile"));
}

UMBRIEL_TEST(outputColorProfileEditReloadRereadsProfile) {
  const TempConfigTree tree;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);

  tree.write("panel.icc", "first");
  setFileMtime(tree.path("panel.icc"), 1000000000);
  tree.write("config.toml", "[output.DP-1]\ncolor_profile = \"panel.icc\"\n");
  CHECK(store.reload().success);
  const std::string first = store.config().outputs[0].colorProfile;
  const auto firstStamp = store.config().outputs[0].colorProfileMtime;

  // An edited profile must read as a changed rule, or the reload applies nothing.
  tree.write("panel.icc", "second");
  setFileMtime(tree.path("panel.icc"), 1000000060);
  const umbriel::ConfigReloadResult edited = store.reload();
  const std::string second = store.config().outputs[0].colorProfile;
  CHECK(edited.success);
  CHECK_EQ(first, second);
  CHECK(firstStamp != store.config().outputs[0].colorProfileMtime);
  CHECK(edited.change.outputs);
  CHECK(edited.effects.outputState);

  // An untouched profile keeps reporting nothing to re-apply.
  const umbriel::ConfigReloadResult unchanged = store.reload();
  CHECK(unchanged.success);
  CHECK(!unchanged.change.any());
}

UMBRIEL_TEST(outputSdrGamutLoadsAndDefaultsToNative) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].sdrGamut == SdrGamut::Native);

  file.write("[output.DP-1]\nsdr_gamut = \"srgb\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrGamut == SdrGamut::Srgb);
  CHECK(!containsDiagnostic(store, "output.DP-1.sdr_gamut"));

  file.write("[output.DP-1]\nsdr_gamut = \"native\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrGamut == SdrGamut::Native);
  CHECK(!containsDiagnostic(store, "output.DP-1.sdr_gamut"));

  file.write("[output.DP-1]\nsdr_gamut = \"srgb\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrGamut == SdrGamut::Srgb);
  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].sdrGamut == SdrGamut::Native);
}

UMBRIEL_TEST(outputSdrGamutRejectsInvalidValuesWithoutUnknownKeyWarnings) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  for (const char* value : {"true", "1", "1.0", "[]", "{}", "\"SRGB\"", "\"wide\"", "\"\""}) {
    file.write("[output.DP-1]\nsdr_gamut = \"srgb\"\n");
    CHECK(store.reload().success);
    CHECK(store.config().outputs[0].sdrGamut == SdrGamut::Srgb);

    file.write("[output.DP-1]\nhdr = \"on\"\nsdr_gamut = " + std::string(value) + "\n");
    CHECK(store.reload().success);
    CHECK_EQ(store.config().outputs.size(), size_t{1});
    CHECK(store.config().outputs[0].hdr == HdrMode::On);
    CHECK(store.config().outputs[0].sdrGamut == SdrGamut::Native);
    CHECK(containsDiagnostic(store, "ignoring output.DP-1.sdr_gamut"));
    CHECK(containsDiagnostic(store, "expected \"srgb\" or \"native\""));
    CHECK(!containsDiagnostic(store, "unknown key"));
  }
}

UMBRIEL_TEST(outputBitDepthLoadsAndDefaults8) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK_EQ(store.config().outputs[0].bitDepth, 8);

  file.write("[output.DP-1]\nbit_depth = 10\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].bitDepth, 10);

  file.write("[output.DP-1]\nbit_depth = 8\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].bitDepth, 8);

  file.write("[output.DP-1]\nbit_depth = 12\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].bitDepth, 8);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.bit_depth"));

  file.write("[output.DP-1]\nbit_depth = \"ten\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].bitDepth, 8);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.bit_depth"));
}

UMBRIEL_TEST(windowOutputPoliciesLoadAndRejectInvalidValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\nmatch.app_id = \"^game$\"\nvrr = \"always\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].vrr == VrrMode::Always);

  file.write("[[window_rule]]\nvrr = \"sometimes\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].vrr);

  // "fullscreen_any" is an output policy only; a window rule rejects it.
  file.write("[[window_rule]]\nvrr = \"fullscreen_any\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].vrr);
  CHECK(containsDiagnostic(store, "ignoring window_rule"));

  file.write("[[window_rule]]\nmatch.app_id = \"^game$\"\nhdr = \"fullscreen\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].hdr == HdrMode::Fullscreen);

  file.write("[[window_rule]]\nhdr = \"sometimes\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].hdr);
}

UMBRIEL_TEST(windowWorkspaceSelectorsPreserveTypesAndRejectInvalidRules) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[[window_rule]]\nmatch.workspace = 2\nblock_capture = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto position = store.config().windowRules.front().matchWorkspace;
  CHECK(position && std::get_if<umbriel::WorkspaceIndex>(&*position) != nullptr);
  CHECK(position && std::get<umbriel::WorkspaceIndex>(*position).value == 2);
  file.write("[[window_rule]]\nmatch.workspace = \"2\"\nblock_capture = true\n");
  const auto changed = store.reload();
  CHECK(changed.success);
  CHECK(changed.effects.viewChrome);
  const auto name = store.config().windowRules.front().matchWorkspace;
  CHECK(name && std::get_if<umbriel::WorkspaceName>(&*name) != nullptr);
  CHECK(name && std::get<umbriel::WorkspaceName>(*name).value == "2");
  for (const std::string invalid : {"0", "65", "-1", "1.5", "true", "\"\"", "[2]", "{}"}) {
    file.write("[[window_rule]]\nmatch.workspace = " + invalid + "\nblock_capture = true\n");
    CHECK(store.reload().success);
    CHECK(store.config().windowRules.empty());
    CHECK(containsDiagnostic(store, "match.workspace"));
  }
}

UMBRIEL_TEST(windowRuleWorkspaceTargetPreservesIntegerAndStringSelectors) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\ndefault_workspace = 2\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto& positionTarget = store.config().windowRules[0].defaultWorkspace;
  const auto* position = positionTarget ? std::get_if<umbriel::WorkspaceIndex>(&*positionTarget) : nullptr;
  CHECK(position != nullptr);
  CHECK(position != nullptr && position->value == 2);
  CHECK(!containsDiagnostic(store, "unknown key window_rule.default_workspace"));

  file.write("[[window_rule]]\ndefault_workspace = 64\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto& limitTarget = store.config().windowRules[0].defaultWorkspace;
  const auto* limit = limitTarget ? std::get_if<umbriel::WorkspaceIndex>(&*limitTarget) : nullptr;
  CHECK(limit != nullptr);
  CHECK(limit != nullptr && limit->value == 64);

  file.write("[[window_rule]]\ndefault_workspace = \"CHAT\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto& nameTarget = store.config().windowRules[0].defaultWorkspace;
  const auto* name = nameTarget ? std::get_if<umbriel::WorkspaceName>(&*nameTarget) : nullptr;
  CHECK(name != nullptr);
  CHECK(name != nullptr && name->value == "CHAT");

  // A numeric-looking string remains a name. It must not silently become a
  // positional selector during parsing.
  file.write("[[window_rule]]\ndefault_workspace = \"2\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto& numericNameTarget = store.config().windowRules[0].defaultWorkspace;
  const auto* numericName = numericNameTarget ? std::get_if<umbriel::WorkspaceName>(&*numericNameTarget) : nullptr;
  CHECK(numericName != nullptr);
  CHECK(numericName != nullptr && numericName->value == "2");

  file.write("[[window_rule]]\ndefault_workspace = \"\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultWorkspace.has_value());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.default_workspace"));

  file.write("[[window_rule]]\ndefault_workspace = false\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultWorkspace.has_value());

  file.write("[[window_rule]]\ndefault_workspace = 0\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultWorkspace.has_value());

  file.write("[[window_rule]]\ndefault_workspace = 65\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultWorkspace.has_value());
}

UMBRIEL_TEST(windowRuleDefaultScratchpadTargetsConfiguredInventory) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\ndefault_scratchpad = \"terminal\"\n[[scratchpad]]\nname = \"terminal\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].defaultScratchpad == "terminal");
  CHECK(!containsDiagnostic(store, "unknown key window_rule.default_scratchpad"));

  file.write("[[window_rule]]\ndefault_scratchpad = \"default\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].defaultScratchpad == "default");

  file.write("[[window_rule]]\ndefault_scratchpad = \"terminal\"\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultScratchpad);
  CHECK(store.config().windowRules[0].opacity == 0.5);
  CHECK(containsDiagnostic(store, "unknown scratchpad 'terminal'"));

  file.write("[[scratchpad]]\nname = \"terminal\"\n[[window_rule]]\ndefault_scratchpad = \"default\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultScratchpad);
  CHECK(containsDiagnostic(store, "unknown scratchpad 'default'"));

  file.write("[[scratchpad]]\nname = \"terminal\"\n[[window_rule]]\ndefault_scratchpad = \"missing\"\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultScratchpad);
  CHECK(store.config().windowRules[0].opacity == 0.5);

  file.write("[[window_rule]]\ndefault_scratchpad = \"\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultScratchpad);
  CHECK(!containsDiagnostic(store, "unknown key window_rule.default_scratchpad"));

  file.write("[[window_rule]]\ndefault_scratchpad = 1\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].defaultScratchpad);
}

UMBRIEL_TEST(securityContextRulesLoadAndKeepTheManagerBlocked) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[[security_context_rule]]\n"
      "match.sandbox_engine = '^org\\.flatpak$'\n"
      "match.app_id = '^org\\.example\\.Bar$'\n"
      "allow_globals = [\"zwlr_layer_shell_v1\"]\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().securityContextRules.size(), size_t{1});
  CHECK(
      store.config().securityContextRules[0].sandboxEnginePatterns.patterns
      == std::vector<std::string>{"^org\\.flatpak$"}
  );
  CHECK(
      store.config().securityContextRules[0].appIdPatterns.patterns == std::vector<std::string>{"^org\\.example\\.Bar$"}
  );
  CHECK_EQ(store.config().securityContextRules[0].allowGlobals.size(), size_t{1});

  file.write("[[security_context_rule]]\nmatch.app_id = '['\nallow_globals = [\"zwlr_layer_shell_v1\"]\n");
  CHECK(store.reload().success);
  CHECK(store.config().securityContextRules.empty());

  // Listing the manager is stripped with a warning; the rest of the rule loads.
  file.write(
      "[[security_context_rule]]\nallow_globals = [\"wp_security_context_manager_v1\", \"zwlr_layer_shell_v1\"]\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().securityContextRules.size(), size_t{1});
  CHECK_EQ(store.config().securityContextRules[0].allowGlobals.size(), size_t{1});
  CHECK(store.config().securityContextRules[0].allowGlobals[0] == "zwlr_layer_shell_v1");
  CHECK(containsDiagnostic(store, "ignoring wp_security_context_manager_v1 in security_context_rule.allow_globals"));

  // A mistake rejects the rule rather than widening it to every restricted client.
  file.write("[[security_context_rule]]\nmatch.ap_id = 'org.example.Bar'\nallow_globals = [\"zwlr_layer_shell_v1\"]\n");
  CHECK(store.reload().success);
  CHECK(store.config().securityContextRules.empty());
  CHECK(containsDiagnostic(store, "ignoring security_context_rule (unknown key in match)"));

  file.write("[[security_context_rule]]\nmatch.app_id = 'org.example.Bar'\nallow_glbals = [\"zwlr_layer_shell_v1\"]\n");
  CHECK(store.reload().success);
  CHECK(store.config().securityContextRules.empty());
  CHECK(containsDiagnostic(store, "ignoring security_context_rule (unknown key)"));

  file.write("[[security_context_rule]]\nmatch.app_id = ''\nallow_globals = [\"zwlr_layer_shell_v1\"]\n");
  CHECK(store.reload().success);
  CHECK(store.config().securityContextRules.empty());

  file.write("[[security_context_rule]]\nmatch.sandbox_engine = 5\nallow_globals = [\"zwlr_layer_shell_v1\"]\n");
  CHECK(store.reload().success);
  CHECK(store.config().securityContextRules.empty());

  file.write("[[security_context_rule]]\nmatch.app_id = 'org.example.Bar'\n");
  CHECK(store.reload().success);
  CHECK(store.config().securityContextRules.empty());
  CHECK(containsDiagnostic(store, "ignoring security_context_rule (allow_globals is empty)"));

  // Only the manager listed leaves nothing to grant.
  file.write("[[security_context_rule]]\nallow_globals = [\"wp_security_context_manager_v1\"]\n");
  CHECK(store.reload().success);
  CHECK(store.config().securityContextRules.empty());
  CHECK(containsDiagnostic(store, "ignoring security_context_rule (allow_globals is empty)"));
}

UMBRIEL_TEST(windowContentTypeMatcherLoadsFixedVocabulary) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  const auto checkValue = [&](const std::string& value, ContentType expected) {
    file.write("[[window_rule]]\nmatch.content_type = \"" + value + "\"\nopacity = 0.9\n");
    CHECK(store.reload().success);
    CHECK_EQ(store.config().windowRules.size(), size_t{1});
    CHECK(store.config().windowRules[0].matchContentType == expected);
    CHECK(!containsDiagnostic(store, "unknown key window_rule.match.content_type"));
  };
  checkValue("none", ContentType::None);
  checkValue("photo", ContentType::Photo);
  checkValue("video", ContentType::Video);
  checkValue("game", ContentType::Game);

  file.write("[[window_rule]]\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(!store.config().windowRules[0].matchContentType);

  file.write("[[window_rule]]\nmatch.content_type = 42\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.opacity"));

  file.write("[[window_rule]]\nmatch.content_type = \"stream\"\nmatch.is_focused = true\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_focused"));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.opacity"));

  file.write("[[window_rule]]\nmatch.content_type = \"Game\"\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
}

UMBRIEL_TEST(windowStartupMatcherLoadsBoolean) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\nmatch.at_startup = true\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchAtStartup == true);
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.at_startup"));

  file.write("[[window_rule]]\nmatch.at_startup = false\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchAtStartup == false);

  file.write("[[window_rule]]\nmatch.at_startup = \"yes\"\nmatch.is_focused = true\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_focused"));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.opacity"));
}

UMBRIEL_TEST(layerMatchersLoadLayerAndStartup) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[layer_rule]]\nmatch.layer = \"top\"\nmatch.at_startup = true\nblur = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().layerRules.size(), size_t{1});
  CHECK(store.config().layerRules[0].matchLayer == umbriel::LayerShellLayer::Top);
  CHECK(store.config().layerRules[0].matchAtStartup == true);
  CHECK(!containsDiagnostic(store, "unknown key layer_rule.match.layer"));
  CHECK(!containsDiagnostic(store, "unknown key layer_rule.match.at_startup"));

  // A layer selector that names no layer rejects the rule, as a wrong value would blur every layer instead.
  file.write("[[layer_rule]]\nmatch.layer = \"sideways\"\nblur = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().layerRules.empty());
}

UMBRIEL_TEST(windowStateMatchersLoadBooleans) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[[window_rule]]\nmatch.is_floating = true\nmatch.is_fullscreen = false\nmatch.is_pinned = false\n"
      "match.is_scratchpad = true\nopacity = 0.9\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchFloating == true);
  CHECK(store.config().windowRules[0].matchFullscreen == false);
  CHECK(store.config().windowRules[0].matchPinned == false);
  CHECK(store.config().windowRules[0].matchScratchpad == true);

  file.write(
      "[[window_rule]]\nmatch.is_floating = \"yes\"\nmatch.is_fullscreen = \"yes\"\nmatch.is_pinned = 1\n"
      "match.is_scratchpad = 0.5\n"
  );
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_floating"));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_fullscreen"));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_pinned"));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_scratchpad"));
}

UMBRIEL_TEST(maximizedMatcherLoadsStrictBoolean) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[[window_rule]]\nmatch.is_maximized = true\nborder_width = 0\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchMaximized == true);
  file.write("[[window_rule]]\nmatch.is_maximized = false\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchMaximized == false);
  file.write("[[window_rule]]\nmatch.is_maximized = \"yes\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_maximized"));
}

UMBRIEL_TEST(maximizedToEdgesMatcherLoadsStrictBoolean) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[[window_rule]]\nmatch.is_maximized_to_edges = true\ntitle_bar = \"off\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchMaximizedToEdges == true);
  file.write("[[window_rule]]\nmatch.is_maximized_to_edges = false\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchMaximizedToEdges == false);
  file.write("[[window_rule]]\nmatch.is_maximized_to_edges = \"yes\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_maximized_to_edges"));
}

UMBRIEL_TEST(windowSandboxEngineMatcherLoadsRegexAndRejectsInvalidValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\nmatch.sandbox_engine = '^org\\.flatpak$'\nblock_capture = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const umbriel::RegexPatterns& engine = store.config().windowRules[0].sandboxEnginePatterns;
  CHECK(engine.patterns == std::vector<std::string>{"^org\\.flatpak$"});
  CHECK(std::regex_search("org.flatpak", engine.regexes[0]));
  CHECK(!std::regex_search("org-flatpak", engine.regexes[0]));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.sandbox_engine"));

  file.write(
      "[[window_rule]]\nmatch.sandbox_engine = [\"^org\\\\.flatpak$\", \"^org\\\\.example\\\\.sandbox$\"]\nopacity = "
      "0.9\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK_EQ(
      store.config().windowRules[0].sandboxEnginePatterns.patterns,
      (std::vector<std::string>{"^org\\.flatpak$", "^org\\.example\\.sandbox$"})
  );

  // A selector that does not parse drops the rule instead of applying it to every window.
  file.write("[[window_rule]]\nmatch.sandbox_engine = 42\nblock_capture = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());

  file.write("[[window_rule]]\nmatch.sandbox_engine = \"[\"\nblock_capture = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
}

UMBRIEL_TEST(windowInitialTitleMatcherLoadsRegexAndRejectsInvalidValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\nmatch.initial_title = [\"^Untitled$\", \"^Loading$\"]\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK_EQ(
      store.config().windowRules[0].initialTitlePatterns.patterns, (std::vector<std::string>{"^Untitled$", "^Loading$"})
  );
  CHECK(store.config().windowRules[0].titlePatterns.patterns.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.initial_title"));

  file.write("[[window_rule]]\nmatch.initial_title = \"[\"\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
}

UMBRIEL_TEST(windowXdgTagMatcherLoadsRegexAndRejectsInvalidValues) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\nmatch.xdg_tag = \"^(game-launcher|game-running)$\"\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const umbriel::RegexPatterns& tag = store.config().windowRules[0].xdgTagPatterns;
  CHECK(tag.patterns == std::vector<std::string>{"^(game-launcher|game-running)$"});
  CHECK(std::regex_search("game-launcher", tag.regexes[0]));
  CHECK(std::regex_search("game-running", tag.regexes[0]));
  CHECK(!std::regex_search("game-settings", tag.regexes[0]));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.xdg_tag"));

  // An array of patterns is the same selector: any one of them matching is enough.
  file.write("[[window_rule]]\nmatch.xdg_tag = [\"^game-launcher$\", \"^game-running$\"]\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK_EQ(
      store.config().windowRules[0].xdgTagPatterns.patterns,
      (std::vector<std::string>{"^game-launcher$", "^game-running$"})
  );
  CHECK(std::regex_search("game-running", store.config().windowRules[0].xdgTagPatterns.regexes[1]));

  // An empty array places no constraint, like leaving the key out.
  file.write("[[window_rule]]\nmatch.app_id = []\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].appIdPatterns.patterns.empty());

  file.write("[[window_rule]]\nopacity = 0.9\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].xdgTagPatterns.patterns.empty());

  file.write("[[window_rule]]\nmatch.xdg_tag = 42\nmatch.is_focused = true\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.match.is_focused"));
  CHECK(!containsDiagnostic(store, "unknown key window_rule.opacity"));

  file.write("[[window_rule]]\nmatch.xdg_tag = \"[\"\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.opacity"));

  // One pattern that does not compile drops the whole rule rather than the rest of the array.
  file.write("[[window_rule]]\nmatch.app_id = [\"^foot$\", \"[\"]\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(!containsDiagnostic(store, "unknown key window_rule.opacity"));

  // An element that is not a string rejects the rule just as a bad regex does.
  file.write("[[window_rule]]\nmatch.app_id = [\"^foot$\", 42]\nopacity = 0.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  CHECK(containsDiagnostic(store, "ignoring window_rule[0].match.app_id (expected array of strings)"));
}

UMBRIEL_TEST(windowTearingOverrideLoadsAsAnOptionalBoolean) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[[window_rule]]\nmatch.app_id = \"^game$\"\ntearing = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].allowTearing && *store.config().windowRules[0].allowTearing);

  file.write("[[window_rule]]\ntearing = false\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules[0].allowTearing && !*store.config().windowRules[0].allowTearing);

  file.write("[[window_rule]]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].allowTearing);

  file.write("[[window_rule]]\ntearing = \"yes\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].allowTearing);
}

UMBRIEL_TEST(windowRuleFloatingSizeTablesLoadIndependentAxesAndClamp) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[[window_rule]]\n"
      "match.app_id = \"^utility$\"\n"
      "default_floating = true\n"
      "default_floating_size = { width = 0.5, height = 0.6 }\n"
      "default_floating_size_px = { width = 640, height = 480 }\n"
  );
  CHECK(store.reload().success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  const auto& rule = store.config().windowRules[0];
  CHECK(rule.defaultFloatingWidth && *rule.defaultFloatingWidth == 0.5);
  CHECK(rule.defaultFloatingHeight && *rule.defaultFloatingHeight == 0.6);
  CHECK(rule.defaultFloatingWidthPx && *rule.defaultFloatingWidthPx == 640);
  CHECK(rule.defaultFloatingHeightPx && *rule.defaultFloatingHeightPx == 480);

  // Each axis is optional, and out-of-range fractions clamp independently.
  file.write("[[window_rule]]\ndefault_floating_size = { width = 3.0, height = 0.01 }\n");
  CHECK(store.reload().success);
  CHECK(
      store.config().windowRules[0].defaultFloatingWidth && *store.config().windowRules[0].defaultFloatingWidth == 1.0
  );
  CHECK(
      store.config().windowRules[0].defaultFloatingHeight && *store.config().windowRules[0].defaultFloatingHeight == 0.1
  );

  file.write("[[window_rule]]\ndefault_floating_size = { width = 0.5 }\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules[0].defaultFloatingWidth);
  CHECK(!store.config().windowRules[0].defaultFloatingHeight);

  file.write("[[window_rule]]\ndefault_floating_size = [0.5, 0.6]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].defaultFloatingWidth);
  CHECK(!store.config().windowRules[0].defaultFloatingHeight);

  file.write("[[window_rule]]\ndefault_floating_width = 0.5\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].defaultFloatingWidth);

  // Non-numeric values are ignored with a diagnostic.
  file.write("[[window_rule]]\ndefault_scrolling_extent = \"half\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].defaultScrollingExtent);
}

UMBRIEL_TEST(outputEnabledFlagParsesAndDefaultsTrue) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\nenabled = false\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(!store.config().outputs[0].enabled);

  file.write("[output.DP-1]\nenabled = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].enabled);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].enabled);

  file.write("[output.DP-1]\nenabled = \"yes\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].enabled);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.enabled"));
}

UMBRIEL_TEST(outputWorkspaceInventoryPreservesCountAndNames) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\nworkspaces = 9\n[output.DP-2]\nworkspaces = [\"3\", \"CHAT\"]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{2});
  if (store.config().outputs.size() == 2) {
    const auto& count = store.config().outputs[0].workspaces;
    const auto& names = store.config().outputs[1].workspaces;
    CHECK(count.has_value());
    CHECK(names.has_value());
    CHECK(count && std::get_if<size_t>(&*count) != nullptr);
    CHECK(count && std::get_if<size_t>(&*count) != nullptr && *std::get_if<size_t>(&*count) == 9);
    const auto* values = names ? std::get_if<std::vector<std::string>>(&*names) : nullptr;
    CHECK(values != nullptr);
    CHECK(values != nullptr && *values == std::vector<std::string>({"3", "CHAT"}));
  }
}

UMBRIEL_TEST(outputMinWorkspacesLoadsAndRequiresDynamicWorkspaces) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\nmin_workspaces = 4\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK_EQ(store.config().outputs[0].minWorkspaces, 4);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].minWorkspaces, 1);

  file.write("[output.DP-1]\nworkspaces = \"dynamic\"\nmin_workspaces = 3\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].minWorkspaces, 3);

  file.write("[output.DP-1]\nmin_workspaces = 99\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs[0].minWorkspaces, 64);
  CHECK(containsDiagnostic(store, "output.DP-1.min_workspaces = 99 out of range, clamped to 64"));

  file.write("[output.DP-1]\nworkspaces = [\"dev\", \"web\"]\nmin_workspaces = 3\n");
  CHECK(!store.reload().success);
  CHECK(containsDiagnostic(store, "output.DP-1.min_workspaces requires dynamic workspaces"));
  CHECK(!containsDiagnostic(store, "unknown key output.DP-1.min_workspaces"));
}

// The wrap switch is an ordinary per-output boolean: it defaults off, survives a
// reload without the key, and rejects a non-boolean the way its neighbours do.
UMBRIEL_TEST(outputCyclicWorkspacesLoadsAndDefaultsOff) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\ncyclic_workspaces = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].cyclicWorkspaces);

  file.write("[output.DP-1]\ncyclic_workspaces = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].cyclicWorkspaces);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].cyclicWorkspaces);

  file.write("[output.DP-1]\ncyclic_workspaces = \"yes\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].cyclicWorkspaces);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.cyclic_workspaces (expected boolean)"));
}

UMBRIEL_TEST(nvidiaSyncWorkaroundReloadsAndDefaultsOn) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[general]\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.nvidiaSyncWorkaround);

  file.write("[general]\nnvidia_sync_workaround = false\n");
  const auto disabled = store.reload();
  CHECK(disabled.success);
  CHECK(disabled.change.general);
  CHECK(!store.config().general.nvidiaSyncWorkaround);

  file.write("[general]\nnvidia_sync_workaround = true\n");
  const auto enabled = store.reload();
  CHECK(enabled.success);
  CHECK(enabled.change.general);
  CHECK(store.config().general.nvidiaSyncWorkaround);

  file.write("[general]\nnvidia_sync_workaround = false\n");
  CHECK(store.reload().success);
  file.write("[general]\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.nvidiaSyncWorkaround);

  file.write("[general]\nnvidia_sync_workaround = \"false\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.nvidiaSyncWorkaround);
  CHECK(containsDiagnostic(store, "ignoring general.nvidia_sync_workaround (expected boolean)"));
  CHECK(!containsDiagnostic(store, "unknown key general.nvidia_sync_workaround"));
}

UMBRIEL_TEST(xwaylandPrimaryOutputLoadsAndCanBeRemoved) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[general]\nxwayland_primary_output = \"DP-1\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().general.xwaylandPrimaryOutput, "DP-1");
  file.write("[general]\nxwayland_primary_output = \"Microstep MSI MAG 275QF CE2M165901246\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().general.xwaylandPrimaryOutput, "Microstep MSI MAG 275QF CE2M165901246");
  file.write("[general]\nxwayland_primary_output = false\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.xwaylandPrimaryOutput.empty());
  CHECK(containsDiagnostic(store, "ignoring general.xwayland_primary_output (expected string)"));
  file.write("[general]\nxwayland_primary_output = \"DP-2\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().general.xwaylandPrimaryOutput, "DP-2");
  file.write("[general]\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.xwaylandPrimaryOutput.empty());
}

UMBRIEL_TEST(outputFocusAtStartupLoadsAndDefaultsOff) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[output.DP-1]\nfocus_at_startup = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), size_t{1});
  CHECK(store.config().outputs[0].focusAtStartup);

  file.write("[output.DP-1]\nfocus_at_startup = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].focusAtStartup);

  file.write("[output.DP-1]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].focusAtStartup);

  file.write("[output.DP-1]\nfocus_at_startup = \"yes\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().outputs[0].focusAtStartup);
  CHECK(containsDiagnostic(store, "ignoring output.DP-1.focus_at_startup (expected boolean)"));
}

UMBRIEL_TEST(workspaceCaptureProtectionLoadsAndRefreshesOnReload) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[[workspace]]\nname = \"private\"\nblock_capture = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().workspaceRules.front().blockCapture.value_or(false));
  file.write("[[workspace]]\nname = \"private\"\nblock_capture = false\n");
  const auto changed = store.reload();
  CHECK(changed.success);
  CHECK(changed.effects.workspaceLayout);
  CHECK(!store.config().workspaceRules.front().blockCapture.value_or(true));
}

UMBRIEL_TEST(globalWorkspaceDeclarationsValidateUniquenessAndFields) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write(
      "[output.DP-1]\nworkspaces = [\"1\", \"2\"]\n"
      "[output.DP-2]\nworkspaces = [\"3\", \"4\"]\n"
      "[[workspace]]\nname = \"gaming\"\nhome_output = \"DP-2\"\npersistent = false\norder = 10\n"
  );
  CHECK(store.reload().success);
  const auto declared = umbriel::resolveDeclaredWorkspaces(store.config());
  CHECK_EQ(declared.size(), size_t{5});
  CHECK(!declared[4].persistent);
  CHECK_EQ(declared[4].homeOutput, std::string{"DP-2"});
  CHECK_EQ(declared[4].order, 10);

  // Duplicate workspace name across outputs is a load error.
  file.write("[output.DP-1]\nworkspaces = [\"1\", \"2\"]\n[output.DP-2]\nworkspaces = [\"2\", \"3\"]\n");
  CHECK(!store.reload().success);
  CHECK(containsDiagnostic(store, "duplicates global workspace name"));

  // `output` on a `name` rule is rejected in favor of `home_output`.
  file.write("[[workspace]]\nname = \"chat\"\noutput = \"DP-1\"\n");
  CHECK(!store.reload().success);
  CHECK(containsDiagnostic(store, "home_output"));

  // `persistent` / `order` on an `index` rule is rejected.
  file.write("[[workspace]]\nindex = 1\npersistent = false\n");
  CHECK(!store.reload().success);
  CHECK(containsDiagnostic(store, "apply only to named workspaces"));
}

UMBRIEL_TEST(semanticColorsLoadFromTheirOwnSection) {
  const TempConfig file;
  file.write(R"(
[colors]
background = "#01020304"
text_primary = "#11121314"
text_muted = "#21222324"
accent_primary = "#31323334"
accent_secondary = "#41424344"
warning = "#51525354"
error = "#61626364"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();
  const auto& colors = store.config().colors;

  CHECK(result.success);
  CHECK_EQ(colors.background[0], 1.0F / 255.0F);
  CHECK_EQ(colors.background[3], 4.0F / 255.0F);
  CHECK_EQ(colors.textPrimary[0], 17.0F / 255.0F);
  CHECK_EQ(colors.textMuted[0], 33.0F / 255.0F);
  CHECK_EQ(colors.accentPrimary[0], 49.0F / 255.0F);
  CHECK_EQ(colors.accentSecondary[0], 65.0F / 255.0F);
  CHECK_EQ(colors.warning[0], 81.0F / 255.0F);
  CHECK_EQ(colors.error[0], 97.0F / 255.0F);
  CHECK(!containsDiagnostic(store, "unknown key colors"));
}

UMBRIEL_TEST(missingIncludesRemainPendingUntilTheyLoad) {
  const TempConfig file;
  file.write("[include]\nfiles = [\"" + file.includeName() + "\"]\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult missing = store.reload();

  CHECK(missing.success);
  CHECK(store.missingIncludes());
  CHECK(containsDiagnostic(store, "include not found"));

  file.writeInclude("[colors]\naccent_primary = \"#123456FF\"\n");
  const umbriel::ConfigReloadResult loaded = store.reload();

  CHECK(loaded.success);
  CHECK(!store.missingIncludes());
  CHECK(!containsDiagnostic(store, "include not found"));
  CHECK_EQ(store.config().colors.accentPrimary[0], 18.0F / 255.0F);
}

UMBRIEL_TEST(unknownIncludeKeysRejectReload) {
  // The merge erases `include` before the config readers run, so the merge is the only place that can report a typo in
  // this section. Every file's own `include` table is checked, not just the root's.
  const TempConfig file;
  file.write("[include]\nfiles = [\"" + file.includeName() + "\"]\ndirs = [\"themes\"]\n");
  file.writeInclude("[include]\npaths = []\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::Config previous = store.config();
  const uint64_t generation = store.generation();
  const umbriel::ConfigReloadResult loaded = store.reload();

  CHECK(!loaded.success);
  CHECK(store.config() == previous);
  CHECK_EQ(store.generation(), generation);
  CHECK(containsDiagnostic(store, "unknown key include.dirs"));
  CHECK(containsDiagnostic(store, "unknown key include.paths"));
  CHECK(!containsDiagnostic(store, "unknown key include.files"));
}

UMBRIEL_TEST(missingOptionalIncludesAreSilentWatchedAndLoadWhenCreated) {
  const TempConfigTree tree;
  const std::filesystem::path optional = tree.path("generated/colors.toml");
  tree.write("config.toml", "[include.optional]\nfiles = [\"generated/colors.toml\"]\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  const umbriel::ConfigReloadResult missing = store.reload();

  CHECK(missing.success);
  CHECK(!store.missingIncludes());
  CHECK(!containsDiagnostic(store, "include not found"));
  CHECK(std::ranges::find(store.watchPaths(), optional) != store.watchPaths().end());

  tree.write("generated/colors.toml", "[colors]\naccent_primary = \"#123456FF\"\n");
  const umbriel::ConfigReloadResult loaded = store.reload();

  CHECK(loaded.success);
  CHECK(!store.missingIncludes());
  CHECK(!containsDiagnostic(store, "include not found"));
  CHECK_EQ(store.config().colors.accentPrimary[0], 18.0F / 255.0F);
}

UMBRIEL_TEST(optionalIncludesExpandPathsAndApplyAfterRequiredIncludes) {
  const TempConfigTree tree;
  const ScopedEnvironment home("HOME", tree.path("home").string());
  const ScopedEnvironment generated("UMBRIEL_OPTIONAL_INCLUDE", tree.path("generated.toml").string());
  tree.write("required.toml", "[layout]\ngap = 11\n");
  tree.write("generated.toml", "[layout]\ngap = 22\n");
  tree.write("home/override.toml", "[layout]\ngap = 33\n");
  tree.write(
      "config.toml",
      "[include]\nfiles = [\"required.toml\"]\n"
      "[include.optional]\nfiles = [\"$UMBRIEL_OPTIONAL_INCLUDE\", \"~/override.toml\"]\n"
  );

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  const umbriel::ConfigReloadResult loaded = store.reload();

  CHECK(loaded.success);
  CHECK_EQ(store.config().layout.gap, 33);
  CHECK(!containsDiagnostic(store, "unknown key include.optional"));
}

UMBRIEL_TEST(malformedOptionalIncludeRejectsReload) {
  const TempConfigTree tree;
  tree.write(
      "config.toml",
      "[layout]\ngap = 7\n"
      "[include.optional]\nfiles = [\"generated.toml\"]\n"
  );

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const uint64_t generation = store.generation();

  tree.write("generated.toml", "[layout\n");
  const umbriel::ConfigReloadResult malformed = store.reload();

  CHECK(!malformed.success);
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.config().layout.gap, 7);
  CHECK(!store.diagnostics().empty());
}

UMBRIEL_TEST(mainFileOverridesIncludedFiles) {
  // Noctalia's rendered theme lands in an include file; the user's root config must win on conflicts while still
  // picking up keys the include alone provides. This is what lets users override generated theme colors.
  const TempConfig file;
  file.write(
      R"(
[colors]
accent_primary = "#ABCDEF00"
[include]
files = [")"
      + file.includeName()
      + R"("]
)"
  );
  file.writeInclude("[colors]\naccent_primary = \"#123456FF\"\nbackground = \"#222222FF\"\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult loaded = store.reload();

  CHECK(loaded.success);
  CHECK_EQ(store.config().colors.accentPrimary[0], 171.0F / 255.0F);
  CHECK_EQ(store.config().colors.background[0], 34.0F / 255.0F);
}

UMBRIEL_TEST(ruleCollectionsAccumulateAcrossIncludesWhilePlainArraysReplace) {
  // Rules are a collection every file contributes to, so an include and the including file both apply, in merge
  // order. Every other array is one value: appending would grow a fixed-arity array past what its reader accepts and
  // would make an overridden autostart list run the include's commands as well.
  const TempConfigTree tree;
  tree.write(
      "rules.toml",
      "[general]\nautostart = [\"from-include\"]\n"
      "[output.DP-1]\nposition = [0, 0]\n"
      "[[window_rule]]\nmatch.app_id = \"^from-include$\"\n"
      "[[layer_rule]]\nmatch.namespace = \"^bar$\"\nblur = true\n"
  );
  tree.write(
      "config.toml",
      "[include]\nfiles = [\"rules.toml\"]\n"
      "[general]\nautostart = [\"from-root\"]\n"
      "[output.DP-1]\nposition = [3072, 0]\n"
      "[[window_rule]]\nmatch.app_id = \"^from-root$\"\n"
  );

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  const umbriel::ConfigReloadResult loaded = store.reload();

  std::vector<std::string> patterns;
  for (const umbriel::WindowRule& rule : store.config().windowRules) {
    for (const std::string& pattern : rule.appIdPatterns.patterns) {
      patterns.push_back(pattern);
    }
  }
  std::vector<std::string> namespaces;
  for (const umbriel::LayerRule& rule : store.config().layerRules) {
    for (const std::string& pattern : rule.namespacePatterns.patterns) {
      namespaces.push_back(pattern);
    }
  }
  const std::vector<std::string> expectedPatterns{"^from-include$", "^from-root$"};
  const std::vector<std::string> expectedNamespaces{"^bar$"};
  const std::vector<std::string> expectedAutostart{"from-root"};
  const std::array<int, 2> expectedPosition{3072, 0};
  const auto output =
      std::ranges::find_if(store.config().outputs, [](const umbriel::OutputRule& rule) { return rule.name == "DP-1"; });
  const bool foundOutput = output != store.config().outputs.end();

  CHECK(loaded.success);
  CHECK(patterns == expectedPatterns);
  CHECK(namespaces == expectedNamespaces);
  CHECK(store.config().general.autostart == expectedAutostart);
  CHECK(foundOutput && output->position.has_value());
  CHECK(foundOutput && output->position.value_or(std::array<int, 2>{}) == expectedPosition);
  CHECK(!containsDiagnostic(store, "position"));
}

// Decoration keys are read from a window rule like every other effect key, so a
// per-window frame, corner radius, and shadow reach the resolve path.
UMBRIEL_TEST(windowRuleDecorationKeysAreRead) {
  const TempConfig file;
  file.write(
      "[[window_rule]]\n"
      "match.app_id = \"^csd-app$\"\n"
      "border_width = 0\n"
      "outer_border_width = 6\n"
      "corner_radius = 0\n"
      "shadow = false\n"
      "blur_client_requests = false\n"
  );

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult loaded = store.reload();

  CHECK(loaded.success);
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  if (store.config().windowRules.empty()) {
    return;
  }
  const umbriel::WindowRule& rule = store.config().windowRules.front();
  CHECK(rule.borderWidth && *rule.borderWidth == 0);
  CHECK(rule.outerBorderWidth && *rule.outerBorderWidth == 6);
  CHECK(rule.cornerRadius && *rule.cornerRadius == 0);
  CHECK(rule.shadow && !*rule.shadow);
  CHECK(rule.blurClientRequests && !*rule.blurClientRequests);
  CHECK(store.diagnostics().empty());
}

UMBRIEL_TEST(windowOpacityAnimationUsesBorderDefaultsAndIndependentTiming) {
  const umbriel::Config defaults;
  CHECK(defaults.animation.windowsOpacity.enabled);
  CHECK_EQ(defaults.animation.windowsOpacity.durationMs, defaults.animation.border.durationMs);
  CHECK(defaults.animation.windowsOpacity.curve == defaults.animation.border.curve);
  const TempConfig file;
  file.write(
      "[animation]\nduration_ms = 800\ncurve = 'linear'\n"
      "[animation.windows_opacity]\nenabled = false\nduration_ms = 350\ncurve = 'easeinoutsine'\n"
  );
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(!store.config().animation.windowsOpacity.enabled);
  CHECK_EQ(store.config().animation.windowsOpacity.durationMs, 350);
  CHECK(store.config().animation.windowsOpacity.curve.easing == umbriel::Easing::EaseInOutSine);
  CHECK_EQ(store.config().animation.border.durationMs, 800);
  CHECK(store.config().animation.border.curve.easing == umbriel::Easing::Linear);
  CHECK(store.diagnostics().empty());

  file.write("[animation]\nduration_ms = 600\ncurve = 'easeinquad'\n");
  CHECK(store.reload().success);
  CHECK(store.config().animation.windowsOpacity.enabled);
  CHECK_EQ(store.config().animation.windowsOpacity.durationMs, 600);
  CHECK(store.config().animation.windowsOpacity.curve.easing == umbriel::Easing::EaseInQuad);

  file.write(
      "[animation.springs]\nsoft = { damping = 0.8, stiffness = 350 }\n"
      "[animation.windows_opacity]\ncurve = 'soft'\n"
  );
  CHECK(store.reload().success);
  CHECK(store.config().animation.windowsOpacity.curve.easing == umbriel::Easing::Spring);
  CHECK_EQ(store.config().animation.windowsOpacity.curve.spring.stiffness, 350.0);
  CHECK(store.diagnostics().empty());
}

UMBRIEL_TEST(emptyRuleArrayDropsRulesFromIncludes) {
  const TempConfig file;
  file.write("window_rule = []\n[include]\nfiles = [\"" + file.includeName() + "\"]\n");
  file.writeInclude("[[window_rule]]\nmatch.app_id = \"^dropped$\"\ndefault_floating = true\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult loaded = store.reload();

  CHECK(loaded.success);
  CHECK(store.config().windowRules.empty());
}

UMBRIEL_TEST(duplicateDeviceRuleAcrossIncludesIsRejected) {
  // Device rules accumulate like any other collection, so restating one in a later file is the same duplicate the
  // reader already rejects within a single file, and the whole reload is refused rather than silently dropping the
  // include's other rules.
  const TempConfigTree tree;
  tree.write("input.toml", "[[input.device]]\nname = \"Acme Keyboard\"\nrepeat_rate = 40\n");
  tree.write(
      "config.toml",
      "[include]\nfiles = [\"input.toml\"]\n"
      "[[input.device]]\nname = \"Acme Mouse\"\nsensitivity = -0.5\n"
  );

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.devices.size(), size_t{2});
  CHECK(store.config().input.findDevice("Acme Keyboard") != nullptr);
  CHECK(store.config().input.findDevice("Acme Mouse") != nullptr);

  tree.write(
      "config.toml",
      "[include]\nfiles = [\"input.toml\"]\n"
      "[[input.device]]\nname = \"Acme Keyboard\"\nrepeat_rate = 60\n"
  );
  const umbriel::ConfigReloadResult duplicate = store.reload();

  CHECK(!duplicate.success);
  CHECK(containsDiagnostic(store, "duplicates device 'Acme Keyboard'"));
  CHECK_EQ(store.config().input.devices.size(), size_t{2});
}

UMBRIEL_TEST(activationPolicyLoadsGloballyAndPerWindow) {
  const TempConfig file;
  file.write(R"(
[general]
focus_on_activate = true

[[window_rule]]
match.app_id = "^game$"
default_focused = false
default_pinned = true
default_scrolling_column = "browser-stack"
default_scrolling_column_order = 20
focus_on_activate = false
default_position = { x = 32, y = 48, anchor = "bottom_left" }

[[window_rule]]
match.app_id = "^centered$"
default_position = { x = 0, y = 0 }
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(store.config().general.focusOnActivate);
  CHECK_EQ(store.config().windowRules.size(), size_t{2});
  CHECK(store.config().windowRules[0].defaultFocused.has_value());
  CHECK(!*store.config().windowRules[0].defaultFocused);
  CHECK(store.config().windowRules[0].defaultPinned.has_value());
  CHECK(*store.config().windowRules[0].defaultPinned);
  CHECK(store.config().windowRules[0].defaultScrollingColumn == "browser-stack");
  CHECK(store.config().windowRules[0].defaultScrollingColumnOrder == 20);
  CHECK(store.config().windowRules[0].focusOnActivate.has_value());
  CHECK(!*store.config().windowRules[0].focusOnActivate);
  CHECK(store.config().windowRules[0].defaultPosition.has_value());
  CHECK_EQ(store.config().windowRules[0].defaultPosition->x, 32);
  CHECK_EQ(store.config().windowRules[0].defaultPosition->y, 48);
  CHECK(store.config().windowRules[0].defaultPosition->anchor == umbriel::WindowPositionAnchor::BottomLeft);
  CHECK(store.config().windowRules[1].defaultPosition.has_value());
  CHECK(store.config().windowRules[1].defaultPosition->anchor == umbriel::WindowPositionAnchor::Center);
}

UMBRIEL_TEST(restoredMaximizePolicyLoadsAndDefaultsOff) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[general]\nhonor_restored_maximize = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.honorRestoredMaximize);

  file.write("[general]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().general.honorRestoredMaximize);
}

UMBRIEL_TEST(modalDialogAttachmentLoadsGloballyAndPerWindow) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[general]\n");
  CHECK(store.reload().success);
  CHECK(store.config().general.attachModalDialogs);

  file.write(
      "[general]\nattach_modal_dialogs = false\n\n[[window_rule]]\nmatch.is_dialog = true\nattach_to_parent = false\n"
  );
  CHECK(store.reload().success);
  CHECK(!store.config().general.attachModalDialogs);
  CHECK_EQ(store.config().windowRules.size(), 1U);
  CHECK(store.config().windowRules[0].matchDialog == true);
  CHECK(store.config().windowRules[0].attachToParent == false);

  // A mistyped match rejects the rule.
  file.write("[[window_rule]]\nmatch.is_dialog = \"yes\"\nattach_to_parent = false\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
}

UMBRIEL_TEST(layoutClientMaximizeLoadsGloballyAndPerWorkspace) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[layout]\nclient_maximize = \"edges\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.clientMaximize == umbriel::ClientMaximize::Edges);

  file.write("[layout]\n\n[[workspace]]\nname = \"dev\"\nlayout.client_maximize = \"edges\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.clientMaximize == umbriel::ClientMaximize::Column);
  CHECK(
      store.config().workspaceRules.size() == 1
      && store.config().workspaceRules[0].layout.clientMaximize == umbriel::ClientMaximize::Edges
  );
}

UMBRIEL_TEST(layoutNewFloatingPlacementResolvesWorkspaceOverridesAndReloadInheritance) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const auto resolve = [&store](std::string_view name) {
    return umbriel::resolveWorkspaceLayout(
        store.config(), {.connector = "DP-1", .make = {}, .model = {}, .serial = {}}, name, 0
    );
  };
  using umbriel::NewFloatingPlacement;

  file.write("[layout]\n");
  CHECK(store.reload().success);
  CHECK(resolve("inherited").newFloatingPlacement == NewFloatingPlacement::Center);

  file.write(R"(
[layout]
new_floating_placement = "cursor"
[[workspace]]
name = "dev"
layout.new_floating_placement = "remaining"
[[workspace]]
name = "other"
layout.new_floating_placement = "random"
)");
  const auto loaded = store.reload();
  CHECK(loaded.success);
  CHECK(loaded.effects.workspaceLayout);
  CHECK(!containsDiagnostic(store, "unknown key"));
  CHECK(resolve("inherited").newFloatingPlacement == NewFloatingPlacement::Cursor);
  CHECK(resolve("dev").newFloatingPlacement == NewFloatingPlacement::Remaining);
  CHECK(resolve("other").newFloatingPlacement == NewFloatingPlacement::Random);

  file.write("[layout]\nnew_floating_placement = \"somewhere\"\n");
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "layout.new_floating_placement"));
  CHECK(!containsDiagnostic(store, "unknown key"));
  CHECK(resolve("inherited").newFloatingPlacement == NewFloatingPlacement::Center);
}

UMBRIEL_TEST(screenshotDestinationsReloadIndependently) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(
      "[screenshot]\npath = 'shot-%Y.png'\ncopy_to_clipboard = false\n"
      "freeze_screen = false\nconfirm_region = false\n"
      "region_modifier = 'space'\nregion_border_width = 2.5\nregion_dim_opacity = 0.25\n"
  );
  CHECK(store.reload().success);
  CHECK(!store.config().screenshot.freezeScreen);
  CHECK(!store.config().screenshot.confirmRegion);
  CHECK(store.config().screenshot.regionModifier == umbriel::RegionModifier::Space);
  CHECK_EQ(store.config().screenshot.regionBorderWidth, 2.5F);
  CHECK_EQ(store.config().screenshot.regionDimOpacity, 0.25F);
  CHECK(!store.config().screenshot.copyToClipboard);
  CHECK(store.config().screenshot.saveToFile);
  CHECK_EQ(store.config().screenshot.path, std::string("shot-%Y.png"));
  file.write("[screenshot]\nsave_to_file = false\n");
  CHECK(store.reload().success);
  CHECK(store.config().screenshot.freezeScreen);
  CHECK(store.config().screenshot.confirmRegion);
  CHECK(store.config().screenshot.regionModifier == umbriel::RegionModifier::None);
  CHECK(store.config().screenshot.copyToClipboard);
  CHECK(!store.config().screenshot.saveToFile);
}

UMBRIEL_TEST(screencastDynamicConfirmationDefaultsOnAndCanBeDisabled) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  file.write("[screencast]\ndisable_dynamic_confirmation = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().screenCast.disableDynamicConfirmation);

  file.write("[screencast]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().screenCast.disableDynamicConfirmation);
}

UMBRIEL_TEST(deviceInputOverridesLoadAndMatchExactNames) {
  const TempConfig file;
  file.write(R"(
[input.keyboard]
layout = "us"
repeat_rate = 25

[input.touchpad]
enabled = false
tap = true
tap_and_drag = true
drag_lock = "sticky"
natural_scroll = true
left_handed = true
accel_profile = "adaptive"
sensitivity = 0.1
scroll_factor = { horizontal = 0.8, vertical = 0.6 }
disable_while_typing = true
disable_on_external_mouse = true
scroll_method = "edge"
click_method = "button_areas"
tap_button_map = "left_middle_right"

[input.mouse]
left_handed = true
accel_profile = "custom 0.2 0.0 0.5 1.0 2.0"
sensitivity = 0.25
scroll_button = "MouseForward"
scroll_button_lock = true

[[input.device]]
name = "Acme Split Keyboard"
layout = ""
variant = ""
repeat_rate = 40
repeat_delay = 250

[[input.device]]
name = "Acme Precision Touchpad"
enabled = true
tap = false
tap_and_drag = false
drag_lock = "off"
natural_scroll = false
left_handed = false
accel_profile = "flat"
sensitivity = -0.5
disable_while_typing = false
scroll_method = "edge"
click_method = "clickfinger"
tap_button_map = "left_right_middle"

[[input.device]]
name = "Acme Gaming Mouse"
accel_profile = "flat"
sensitivity = -0.5
scroll_button = "MouseBack"
scroll_button_lock = false
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();
  const auto& input = store.config().input;

  CHECK(result.success);
  CHECK(input.mouse.accelProfile.has_value());
  CHECK(input.mouse.accelProfile->kind == umbriel::AccelProfile::Kind::Custom);
  CHECK_EQ(input.mouse.accelProfile->step, 0.2);
  CHECK_EQ(input.mouse.accelProfile->points, std::vector<double>({0.0, 0.5, 1.0, 2.0}));
  CHECK_EQ(input.mouse.sensitivity, 0.25);
  CHECK(input.mouse.scrollButton == std::optional<uint32_t>(BTN_EXTRA));
  CHECK(input.mouse.scrollButtonLock == std::optional<bool>(true));
  CHECK(input.mouse.leftHanded == std::optional<bool>(true));
  CHECK(input.touchpad.accelProfile.has_value());
  if (input.touchpad.accelProfile.has_value()) {
    CHECK(input.touchpad.accelProfile->kind == umbriel::AccelProfile::Kind::Adaptive);
  }
  CHECK(input.touchpad.sensitivity == std::optional<double>(0.1));
  CHECK(input.touchpad.scrollFactor.has_value());
  CHECK(input.touchpad.scrollFactor->horizontal == std::optional<double>(0.8));
  CHECK(input.touchpad.scrollFactor->vertical == std::optional<double>(0.6));
  CHECK(input.touchpad.disableWhileTyping == std::optional<bool>(true));
  CHECK(input.touchpad.disableOnExternalMouse == std::optional<bool>(true));
  CHECK(input.touchpad.tapAndDrag == std::optional<bool>(true));
  CHECK(input.touchpad.dragLock == std::optional(umbriel::DragLock::Sticky));
  CHECK(input.touchpad.scrollMethod == std::optional(umbriel::ScrollMethod::Edge));
  CHECK(input.touchpad.clickMethod == std::optional(umbriel::ClickMethod::ButtonAreas));
  CHECK(input.touchpad.tapButtonMap == std::optional(umbriel::TapButtonMap::LeftMiddleRight));
  CHECK(input.touchpad.leftHanded == std::optional<bool>(true));
  CHECK(!input.touchpad.enabled);
  CHECK_EQ(input.devices.size(), size_t{3});

  const auto* keyboard = input.findDevice("Acme Split Keyboard");
  CHECK(keyboard != nullptr);
  if (keyboard != nullptr) {
    CHECK(keyboard->layout == std::optional<std::string>(""));
    CHECK(keyboard->variant == std::optional<std::string>(""));
    CHECK(keyboard->repeatRate == std::optional<int>(40));
    CHECK(keyboard->repeatDelay == std::optional<int>(250));
  }

  const auto* touchpad = input.findDevice("Acme Precision Touchpad");
  CHECK(touchpad != nullptr);
  if (touchpad != nullptr) {
    CHECK(touchpad->tap == std::optional<bool>(false));
    CHECK(touchpad->tapAndDrag == std::optional<bool>(false));
    CHECK(touchpad->dragLock == std::optional(umbriel::DragLock::Off));
    CHECK(touchpad->naturalScroll == std::optional<bool>(false));
    CHECK(touchpad->leftHanded == std::optional<bool>(false));
    CHECK(touchpad->accelProfile.has_value());
    if (touchpad->accelProfile.has_value()) {
      CHECK(touchpad->accelProfile->kind == umbriel::AccelProfile::Kind::Flat);
    }
    CHECK(touchpad->sensitivity == std::optional<double>(-0.5));
    CHECK(touchpad->disableWhileTyping == std::optional<bool>(false));
    CHECK(touchpad->scrollMethod == std::optional(umbriel::ScrollMethod::Edge));
    CHECK(touchpad->clickMethod == std::optional(umbriel::ClickMethod::ClickFinger));
    CHECK(touchpad->tapButtonMap == std::optional(umbriel::TapButtonMap::LeftRightMiddle));
    CHECK(touchpad->enabled == std::optional<bool>(true));
  }

  const auto* mouse = input.findDevice("Acme Gaming Mouse");
  CHECK(mouse != nullptr);
  if (mouse != nullptr) {
    CHECK(mouse->accelProfile.has_value());
    CHECK(mouse->accelProfile->kind == umbriel::AccelProfile::Kind::Flat);
    CHECK(mouse->sensitivity == std::optional<double>(-0.5));
    CHECK(!mouse->clickMethod.has_value());
    CHECK(mouse->scrollButton == std::optional<uint32_t>(BTN_SIDE));
    CHECK(mouse->scrollButtonLock == std::optional<bool>(false));
    CHECK(!mouse->leftHanded.has_value());
    CHECK(!mouse->enabled.has_value());
  }

  CHECK(input.findDevice("acme split keyboard") == nullptr);
  CHECK(input.findDevice("Acme") == nullptr);
}

UMBRIEL_TEST(mouseAccelerationPreservesDeviceProfileByDefault) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.mouse.accelProfile.has_value());
  CHECK_EQ(defaults.input.mouse.sensitivity, 0.0);
}

UMBRIEL_TEST(mouseScrollButtonDefaultsToUnset) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.mouse.scrollButton.has_value());
  CHECK(!defaults.input.mouse.scrollButtonLock.has_value());
}

UMBRIEL_TEST(touchpadAccelerationDefaultsToUnset) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.touchpad.accelProfile.has_value());
  CHECK(!defaults.input.touchpad.sensitivity.has_value());
}

UMBRIEL_TEST(touchpadScrollMethodDefaultsToUnset) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.touchpad.scrollMethod.has_value());
}

UMBRIEL_TEST(scrollMethodVariantsLoadWithCaseFolding) {
  const TempConfig file;
  file.write(R"(
[input.touchpad]
scroll_method = "Two_Finger"

[[input.device]]
name = "Acme Precision Touchpad"
scroll_method = "None"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();
  CHECK(result.success);
  const auto& input = store.config().input;
  CHECK(input.touchpad.scrollMethod == std::optional(umbriel::ScrollMethod::TwoFinger));
  const auto* device = input.findDevice("Acme Precision Touchpad");
  CHECK(device != nullptr);
  if (device != nullptr) {
    CHECK(device->scrollMethod == std::optional(umbriel::ScrollMethod::None));
  }
}

UMBRIEL_TEST(touchpadScrollFactorDefaultsToUnset) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.touchpad.scrollFactor.has_value());
}

UMBRIEL_TEST(touchpadDisableWhileTypingDefaultsToUnset) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.touchpad.disableWhileTyping.has_value());
}

UMBRIEL_TEST(touchpadDisableOnExternalMouseDefaultsToUnset) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.touchpad.disableOnExternalMouse.has_value());
}

UMBRIEL_TEST(touchpadTapDefaultsToEnabled) {
  const umbriel::Config defaults;
  CHECK(defaults.input.touchpad.tap == std::optional<bool>(true));
}

UMBRIEL_TEST(cursorFollowsFocusDefaultsToDisabled) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.cursor.followsFocus);
}

UMBRIEL_TEST(hardwareCursorCanBeDisabled) {
  const TempConfig file;
  file.write(R"(
[input.cursor]
hardware_cursor = false
follows_focus = true
hide_when_typing = true
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(!store.config().input.cursor.hardwareCursor);
  CHECK(store.config().input.cursor.followsFocus);
  CHECK(store.config().input.cursor.hideWhenTyping);
  CHECK(!containsDiagnostic(store, "unknown key input.cursor.hardware_cursor"));
  CHECK(!containsDiagnostic(store, "unknown key input.cursor.follows_focus"));
  CHECK(!containsDiagnostic(store, "unknown key input.cursor.hide_when_typing"));
}

UMBRIEL_TEST(cursorHideTimeoutLoads) {
  const TempConfig file;
  file.write(R"(
[input.cursor]
hide_timeout_ms = 1500
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.config().input.cursor.hideTimeoutMs, 1500);
  CHECK(!containsDiagnostic(store, "unknown key input.cursor.hide_timeout_ms"));

  file.write("[input.cursor]\nhide_timeout = 15\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.cursor.hideTimeoutMs, 0);
  CHECK(containsDiagnostic(store, "unknown key input.cursor.hide_timeout"));
}

UMBRIEL_TEST(dragEdgeScrollLoads) {
  const umbriel::Config defaults;
  CHECK(defaults.input.dragEdgeScroll.enabled);
  CHECK_EQ(defaults.input.dragEdgeScroll.triggerZone, 30);
  CHECK_EQ(defaults.input.dragEdgeScroll.delayMs, 100);
  CHECK_EQ(defaults.input.dragEdgeScroll.maxSpeed, 1500.0);

  const TempConfig file;
  file.write(R"(
[input.drag_edge_scroll]
enabled = false
trigger_zone = 48
delay_ms = 250
max_speed = 900.0
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(!store.config().input.dragEdgeScroll.enabled);
  CHECK_EQ(store.config().input.dragEdgeScroll.triggerZone, 48);
  CHECK_EQ(store.config().input.dragEdgeScroll.delayMs, 250);
  CHECK_EQ(store.config().input.dragEdgeScroll.maxSpeed, 900.0);
  CHECK(!containsDiagnostic(store, "unknown key input.drag_edge_scroll.trigger_zone"));

  file.write("[input.drag_edge_scroll]\ntrigger = 48\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.dragEdgeScroll.triggerZone, 30);
  CHECK(containsDiagnostic(store, "unknown key input.drag_edge_scroll.trigger"));
}

UMBRIEL_TEST(dwellClickLoads) {
  const umbriel::Config defaults;
  CHECK(!defaults.input.dwellClick.enabled);
  CHECK_EQ(defaults.input.dwellClick.delayMs, 150);
  CHECK_EQ(defaults.input.dwellClick.dwellMs, 500);
  CHECK_EQ(defaults.input.dwellClick.motionThreshold, 5.0);
  CHECK(defaults.input.dwellClick.defaultMode == umbriel::DwellClickMode::Left);
  CHECK(!defaults.input.dwellClick.modeLocked);
  CHECK(defaults.input.dwellClick.indicator.enabled);
  CHECK_EQ(defaults.input.dwellClick.indicator.width, 4.0);
  CHECK(!defaults.input.dwellClick.indicator.radius.has_value());

  const TempConfig file;
  file.write(R"(
[input.dwell_click]
enabled = true
delay_ms = 200
dwell_ms = 800
motion_threshold = 12.5
default_mode = "drag"
mode_locked = true

[input.dwell_click.indicator]
enabled = false
color = "#ff000080"
width = 6.0
radius = 24.0
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(store.config().input.dwellClick.enabled);
  CHECK_EQ(store.config().input.dwellClick.delayMs, 200);
  CHECK_EQ(store.config().input.dwellClick.dwellMs, 800);
  CHECK_EQ(store.config().input.dwellClick.motionThreshold, 12.5);
  CHECK(store.config().input.dwellClick.defaultMode == umbriel::DwellClickMode::Drag);
  CHECK(store.config().input.dwellClick.modeLocked);
  CHECK(!store.config().input.dwellClick.indicator.enabled);
  CHECK_EQ(store.config().input.dwellClick.indicator.width, 6.0);
  CHECK(store.config().input.dwellClick.indicator.radius == std::optional<double>{24.0});
}

UMBRIEL_TEST(invalidCustomAccelerationCurveIsRejected) {
  const TempConfig file;
  file.write(R"(
[input.mouse]
accel_profile = "custom 0.2 1.0"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(!store.config().input.mouse.accelProfile.has_value());
  CHECK(containsDiagnostic(store, "custom <step> <points...>"));
}

UMBRIEL_TEST(invalidClickMethodIsRejectedAndStillClaimsTheKey) {
  const TempConfig file;
  file.write(R"(
[input.touchpad]
click_method = "button-areas"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(!store.config().input.touchpad.clickMethod.has_value());
  CHECK(!containsDiagnostic(store, "unknown key input.touchpad.click_method"));
}

UMBRIEL_TEST(invalidTapButtonMapIsRejectedAndStillClaimsTheKey) {
  const TempConfig file;
  file.write(R"(
[input.touchpad]
tap_button_map = "lmr"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(!store.config().input.touchpad.tapButtonMap.has_value());
  CHECK(!containsDiagnostic(store, "unknown key input.touchpad.tap_button_map"));
}

UMBRIEL_TEST(scrollButtonRejectsEvdevCodesAndStillClaimsTheKey) {
  const TempConfig file;
  file.write(R"(
[input.mouse]
scroll_button = 275
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(!store.config().input.mouse.scrollButton.has_value());
  CHECK(!containsDiagnostic(store, "unknown key input.mouse.scroll_button"));

  file.write("[input.mouse]\nscroll_button = \"button8\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().input.mouse.scrollButton.has_value());
}

UMBRIEL_TEST(scrollButtonReportsBindsItTakesOver) {
  const TempConfig file;
  file.write(R"(
[input.mouse]
scroll_button = "MouseBack"

[keybinds]
"Mod+MouseBack" = "overview-toggle"
"Mod+MouseForward" = "overview-close"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(store.config().input.mouse.scrollButton == std::optional<uint32_t>(BTN_SIDE));
  CHECK(containsDiagnostic(store, "input.mouse.scroll_button claims MouseBack for scrolling"));

  file.write(R"(
[input.mouse]
scroll_button = "MouseBack"

[keybinds]
"Mod+MouseForward" = "overview-close"
)");
  CHECK(store.reload().success);
  CHECK(!containsDiagnostic(store, "claims MouseBack for scrolling"));
}

UMBRIEL_TEST(keyboardOptionsLoadGloballyAndPerDevice) {
  const TempConfig file;
  file.write(R"(
[input.keyboard]
layout = "us,de"
options = "grp:alt_shift_toggle"

[[input.device]]
name = "Acme Split Keyboard"
layout = "us,fr"
options = "grp:win_space_toggle"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();
  const auto& input = store.config().input;

  CHECK(result.success);
  CHECK(!containsDiagnostic(store, "unknown key input.keyboard.options"));
  CHECK(!containsDiagnostic(store, "invalid XKB configuration"));
  CHECK_EQ(input.keyboard.layout, std::string{"us,de"});
  CHECK_EQ(input.keyboard.options, std::string{"grp:alt_shift_toggle"});

  const auto* device = input.findDevice("Acme Split Keyboard");
  CHECK(device != nullptr);
  if (device != nullptr) {
    CHECK(device->layout == std::optional<std::string>("us,fr"));
    CHECK(device->options == std::optional<std::string>("grp:win_space_toggle"));
  }
}

UMBRIEL_TEST(keyboardTrackLayoutLoadsAndRejectsUnknownValues) {
  const TempConfig file;
  file.write("[input.keyboard]\ntrack_layout = \"window\"\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.keyboard.trackLayout, TrackLayout::Window);
  CHECK(!containsDiagnostic(store, "unknown key input.keyboard.track_layout"));

  file.write("[input.keyboard]\ntrack_layout = \"surface\"\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().input.keyboard.trackLayout, TrackLayout::Global);
}

UMBRIEL_TEST(tabletConfigLoads) {
  const TempConfig file;
  file.write(R"(
[input.tablet]
enabled = false
map_to_output = "DP-1"
map_to_focused_output = true
map_to_focused_window = true
left_handed = true
calibration_matrix = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0]
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();
  const auto& tablet = store.config().input.tablet;

  CHECK(result.success);
  CHECK(!tablet.enabled);
  CHECK_EQ(tablet.mapToOutput, std::string{"DP-1"});
  CHECK(tablet.mapToFocusedOutput);
  CHECK(tablet.mapToFocusedWindow);
  CHECK(tablet.leftHanded);
  CHECK(tablet.calibrationMatrix.has_value());
  if (tablet.calibrationMatrix.has_value()) {
    CHECK_EQ(*tablet.calibrationMatrix, (std::array<float, 6>{1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F}));
  }
}

UMBRIEL_TEST(tabletCalibrationMatrixRejectsWrongShape) {
  const TempConfig file;
  file.write(R"(
[input.tablet]
calibration_matrix = [1.0, 2.0, 3.0, 4.0, 5.0]
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(!store.config().input.tablet.calibrationMatrix.has_value());
  CHECK(containsDiagnostic(store, "calibration_matrix"));

  const TempConfig stringElement;
  stringElement.write(R"(
[input.tablet]
calibration_matrix = [1.0, 2.0, 3.0, "x", 5.0, 6.0]
)");

  store.setRootPath(stringElement.path(), true);
  const umbriel::ConfigReloadResult second = store.reload();

  CHECK(second.success);
  CHECK(!store.config().input.tablet.calibrationMatrix.has_value());
  CHECK(containsDiagnostic(store, "calibration_matrix"));
}

UMBRIEL_TEST(tabletConfigDefaults) {
  const umbriel::Config defaults;
  const auto& tablet = defaults.input.tablet;
  CHECK(tablet.enabled);
  CHECK_EQ(tablet.mapToOutput, std::string{});
  CHECK(!tablet.mapToFocusedOutput);
  CHECK(!tablet.mapToFocusedWindow);
  CHECK(!tablet.leftHanded);
  CHECK(!tablet.calibrationMatrix.has_value());
}

UMBRIEL_TEST(animationEffectsResolveIncludedPresetsAcrossAllEventsAndTrackContentChanges) {
  const TempConfigTree tree;
  const std::array sections{"windows_in", "windows_out", "windows_move",  "workspaces", "overview",
                            "scratchpad", "border",      "dim_unfocused", "layers"};
  std::string theme = "[effects.preset.reveal]\nkind = 'animation'\nshader = 'effect.glsl'\n";
  for (const char* section : sections) {
    theme += std::format("[animation.{}]\neffect = 'reveal'\n", section);
  }
  tree.write("config.toml", "[include]\nfiles = ['theme/animation.toml']\n");
  tree.write("theme/animation.toml", theme);
  tree.write("theme/effect.glsl", "first shader");
  tree.write("effect.glsl", "wrong source directory");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto& animation = store.config().animation;
  const std::array effects{&animation.windowsIn.effect,  &animation.windowsOut.effect,   &animation.windowsMove.effect,
                           &animation.workspaces.effect, &animation.overview.effect,     &animation.scratchpad.effect,
                           &animation.border.effect,     &animation.dimUnfocused.effect, &animation.layers.effect};
  for (const auto* effect : effects) {
    CHECK_EQ(*effect, std::string("reveal"));
  }
  const umbriel::EffectPreset* reveal = umbriel::findEffectPreset(store.config().effects, "reveal");
  CHECK(reveal != nullptr);
  if (reveal != nullptr) {
    CHECK_EQ(reveal->shader.code, std::string("first shader"));
    CHECK(reveal->shader.file == tree.path("theme/effect.glsl"));
  }
  CHECK(!containsDiagnostic(store, "unknown key"));
  CHECK_EQ(std::ranges::count(store.watchPaths(), tree.path("theme/effect.glsl")), 1);

  tree.write("theme/effect.glsl", "edited shader");
  const auto edited = store.reload();
  CHECK(edited.success);
  CHECK(edited.effects.effects);
  CHECK(!edited.effects.animation);
  reveal = umbriel::findEffectPreset(store.config().effects, "reveal");
  CHECK(reveal != nullptr && reveal->shader.code == "edited shader");

  tree.write("theme/replacement.glsl", "replacement shader");
  tree.write(
      "theme/animation.toml",
      "[effects.preset.reveal]\nkind = 'animation'\nshader = 'replacement.glsl'\n[animation.windows_in]\neffect = "
      "'reveal'\n"
  );
  CHECK(store.reload().success);
  CHECK(std::ranges::find(store.watchPaths(), tree.path("theme/effect.glsl")) == store.watchPaths().end());
  CHECK(store.config().animation.layers.effect.empty());
  CHECK_EQ(store.config().animation.windowsIn.effect, std::string("reveal"));
  reveal = umbriel::findEffectPreset(store.config().effects, "reveal");
  CHECK(reveal != nullptr && reveal->shader.code == "replacement shader");
}

UMBRIEL_TEST(removedAnimationShaderKeyIsUnknown) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[animation.windows_in]\nshader = \"reveal.glsl\"\n");
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "unknown key animation.windows_in.shader"));
  CHECK(store.config().animation.windowsIn.effect.empty());
}

UMBRIEL_TEST(animationUsesCanonicalTopLevelNamespace) {
  const TempConfig file;
  file.write(R"(
[animation]
enabled = false
duration_ms = 320
curve = "linear"

[animation.beziers]
custom = [0.1, 0.2, 0.3, 1.0]

[animation.springs]
bouncy = { damping = 0.5, stiffness = 200 }

[animation.windows_in]
enabled = false
duration_ms = 450
curve = "custom"
style = "zoom"
scale = 0.7

[animation.windows_out]
curve = "bouncy"
style = "popin"
scale = 0.6

[animation.overview]
enabled = false
duration_ms = 700
curve = "custom"

[animation.scratchpad]
dim = 0.4
blur = true
blur_strength = 0.35
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();
  const auto& animation = store.config().animation;

  CHECK(result.success);
  CHECK(!animation.enabled);
  CHECK_EQ(animation.durationMs, 320);
  CHECK(animation.curve.easing == umbriel::Easing::Linear);
  CHECK(!animation.windowsIn.enabled);
  CHECK_EQ(animation.windowsIn.durationMs, 450);
  CHECK(animation.windowsIn.curve.easing == umbriel::Easing::CustomBezier);
  CHECK(animation.windowsIn.style == umbriel::WindowAnimationStyle::Zoom);
  CHECK_EQ(animation.windowsIn.scale, 0.7);
  CHECK(animation.windowsOut.curve.easing == umbriel::Easing::Spring);
  CHECK(animation.windowsOut.style == umbriel::WindowAnimationStyle::Popin);
  CHECK_EQ(animation.windowsOut.scale, 0.6);
  CHECK(!animation.overview.enabled);
  CHECK_EQ(animation.overview.durationMs, 700);
  CHECK(animation.overview.curve.easing == umbriel::Easing::CustomBezier);
  // The shared curve reaches every duration-based event, but the filmstrip settle keeps its spring until asked.
  CHECK(animation.overview.workspaceCurve.easing == umbriel::Easing::Spring);
  CHECK_EQ(animation.overview.workspaceCurve.spring.stiffness, 1000.0);
  CHECK_EQ(animation.windowsMove.durationMs, 320);
  CHECK_EQ(animation.scratchpad.dim, 0.4);
  CHECK(animation.scratchpad.blur);
  CHECK_EQ(animation.scratchpad.blurStrength, 0.35);

  file.write(R"(
[appearance.animations]
enabled = false

[animations]
enabled = false

[animation.fade]
enabled = true
)");
  CHECK(store.reload().success);
  CHECK(store.config().animation.enabled);
  CHECK(!store.config().animation.layers.enabled);
  CHECK(containsDiagnostic(store, "unknown key appearance.animations"));
  CHECK(containsDiagnostic(store, "unknown key animations"));
  CHECK(containsDiagnostic(store, "unknown key animation.fade"));
}

UMBRIEL_TEST(environmentRequiresStringValuesAndPortableNames) {
  const TempConfig file;
  file.write(R"(
[environment]
DXVK_HDR = "1"
_PRIVATE = "kept"
"9INVALID" = "ignored"
"HAS-HYPHEN" = "ignored"
NOT_A_STRING = 1
WAYLAND_DISPLAY = "wrong"
LIBEI_SOCKET = "/nonexistent/umbriel-test-eis"
UMBRIEL_DINIT_READY_FD = "4"
UMBRIEL_DESKTOP_ID = "wrong"
UMBRIEL_DESKTOP_CONFIG = "/wrong"
UMBRIEL_DEFAULT_CONFIG = "/wrong"
WLR_DRM_DEVICES = "/dev/dri/card0"
WLR_RENDER_DRM_DEVICE = "/dev/dri/renderD128"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.config().environment.variables.size(), size_t{4});
  CHECK(
      std::ranges::find(store.config().environment.variables, std::pair{std::string{"DXVK_HDR"}, std::string{"1"}})
      != store.config().environment.variables.end()
  );
  CHECK(
      std::ranges::find(store.config().environment.variables, std::pair{std::string{"_PRIVATE"}, std::string{"kept"}})
      != store.config().environment.variables.end()
  );
  CHECK(
      std::ranges::find(
          store.config().environment.variables, std::pair{std::string{"WLR_DRM_DEVICES"}, std::string{"/dev/dri/card0"}}
      )
      != store.config().environment.variables.end()
  );
  CHECK(
      std::ranges::find(
          store.config().environment.variables,
          std::pair{std::string{"WLR_RENDER_DRM_DEVICE"}, std::string{"/dev/dri/renderD128"}}
      )
      != store.config().environment.variables.end()
  );
  CHECK(containsDiagnostic(store, R"(ignoring environment key "9INVALID" (expected [A-Za-z_][A-Za-z0-9_]*))"));
  CHECK(containsDiagnostic(store, R"(ignoring environment key "HAS-HYPHEN" (expected [A-Za-z_][A-Za-z0-9_]*))"));
  CHECK(containsDiagnostic(store, "ignoring environment.NOT_A_STRING (expected string)"));
  CHECK(containsDiagnostic(store, "ignoring environment.WAYLAND_DISPLAY (reserved by Umbriel)"));
  CHECK(containsDiagnostic(store, "ignoring environment.LIBEI_SOCKET (reserved by Umbriel)"));
  CHECK(!containsDiagnostic(store, "unknown key environment.DXVK_HDR"));
  CHECK(!containsDiagnostic(store, "unknown key environment._PRIVATE"));
}

UMBRIEL_TEST(drmConfigurationLoadsAndNormalizesSelectors) {
  const TempConfig file;
  file.write(R"(
[drm]
ignored_devices = [
  "/dev/dri/by-path/pci-0000:01:00.0-card",
  "/dev/dri/by-path/pci-0000:01:00.0-card",
]
ignored_pci_addresses = ["0000:01:00.0", "0000:01:00.0"]
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(store.config().drm.configured());
  CHECK_EQ(store.config().drm.ignoredDevices.size(), size_t{1});
  CHECK_EQ(store.config().drm.ignoredPciAddresses, std::vector<std::string>{"0000:01:00.0"});
  CHECK(containsDiagnostic(store, "ignoring duplicate drm.ignored_devices"));
  CHECK(containsDiagnostic(store, "ignoring duplicate drm.ignored_pci_addresses"));

  file.write(R"(
[drm]
ignored_pci_addresses = ["0000:AB:0C.7"]
)");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().drm.ignoredPciAddresses, std::vector<std::string>{"0000:ab:0c.7"});
}

UMBRIEL_TEST(emptyDrmTableKeepsTheCompatibilityPath) {
  const TempConfig file;
  file.write("[drm]\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  CHECK(store.reload().success);
  CHECK(!store.config().drm.configured());
}

UMBRIEL_TEST(drmPathsPreserveSymlinkSensitiveComponents) {
  const TempConfig file;
  file.write(R"(
[drm]
ignored_devices = ["/dev/dri/excluded/../card0"]
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  CHECK(store.reload().success);
  CHECK_EQ(store.config().drm.ignoredDevices, std::vector<std::string>{"/dev/dri/excluded/../card0"});
}

UMBRIEL_TEST(drmConfigurationRejectsUnsafeSelectors) {
  const TempConfig file;
  file.write(R"(
[drm]
ignored_pci_addresses = ["0000:01:00.0"]
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  const umbriel::Config previous = store.config();

  file.write(R"(
[drm]
ignored_devices = [1, "relative-card"]
ignored_pci_addresses = ["01:00.0", "0000:01:00.8", "0000:01:20.0"]
render_device = "/dev/dri/renderD128"
surprise = true
)");

  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(!result.success);
  CHECK(store.config() == previous);
  CHECK(containsDiagnostic(store, "drm.ignored_devices must be a string"));
  CHECK(containsDiagnostic(store, "drm.ignored_devices must be an absolute path"));
  CHECK(containsDiagnostic(store, "invalid drm.ignored_pci_addresses entry"));
  CHECK(containsDiagnostic(store, "unknown key drm.render_device"));
  CHECK(containsDiagnostic(store, "unknown key drm.surprise"));
}

UMBRIEL_TEST(initialConfigErrorsStartWithDefaults) {
  struct Case {
    const char* config;
    const char* diagnostic;
  };
  constexpr std::array cases{
      Case{"workspace = \"invalid\"\n", "workspace must be a [[workspace]] array of tables"},
      Case{"workspace =\n", "Error while parsing"},
      Case{"[drm]\nignored_pci_addresses = [\"invalid\"]\n", "invalid drm.ignored_pci_addresses entry"},
      Case{
          "workspace = \"invalid\"\n\n[drm]\nignored_pci_addresses = [\"0000:01:00.0\"]\n",
          "workspace must be a [[workspace]] array of tables"
      },
      Case{"[drm]\nignored_devices = [\"/dev/dri/card0\"\n", "Error while parsing array"},
  };
  for (const Case& entry : cases) {
    const TempConfig file;
    file.write(entry.config);

    ConfigStore& store = umbriel::configStore();
    const uint64_t generation = store.generation();

    store.load(file.path().c_str());
    CHECK_EQ(store.generation(), generation + 1);
    CHECK(!store.config().drm.configured());
    CHECK(containsDiagnostic(store, entry.diagnostic));
  }
}

UMBRIEL_TEST(initialIncludedSyntaxErrorsStartWithDefaults) {
  const TempConfig file;
  file.write("[include]\nfiles = [\"" + file.includeName() + "\"]\n");
  file.writeInclude("[drm]\nignored_pci_addresses = [\"0000:01:00.0\"\n");

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();

  store.load(file.path().c_str());
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(!store.config().drm.configured());
  CHECK(containsDiagnostic(store, "Error while parsing array"));
}

UMBRIEL_TEST(invalidIncludeDirectivesKeepPreviousConfigOnReload) {
  const TempConfigTree tree;
  const std::filesystem::path root = tree.path("config.toml");
  tree.write("hardware.toml", "[drm]\nignored_pci_addresses = [\"0000:01:00.0\"]\n");
  tree.write("config.toml", "[include]\nfiles = [\"hardware.toml\"]\n");

  ConfigStore& store = umbriel::configStore();
  store.load(root.c_str());
  const umbriel::Config previous = store.config();
  const uint64_t generation = store.generation();

  constexpr std::array invalidIncludes{
      "include = [\"hardware.toml\"]\n",
      "[include]\nfiles = \"hardware.toml\"\n",
      "[include]\nfiles = [\"hardware.toml\", 42]\n",
      "[include]\nfile = [\"hardware.toml\"]\n",
      "[include]\nfiles = [\"hardware.toml\\u0000missing\"]\n",
  };
  for (const char* include : invalidIncludes) {
    tree.write("config.toml", include);

    CHECK(!store.reload().success);
    CHECK_EQ(store.generation(), generation);
    CHECK(store.config() == previous);
  }
}

UMBRIEL_TEST(initialUnreadableConfigStartsWithDefaults) {
  const TempConfig file;
  file.write("[drm]\nignored_devices = [\"/dev/dri/card0\"]\n");
  std::filesystem::permissions(file.path(), std::filesystem::perms::none);
  CHECK(access(file.path().c_str(), R_OK) != 0);

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();

  store.load(file.path().c_str());
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(!store.config().drm.configured());
  CHECK(containsDiagnostic(store, "File could not be opened for reading"));
}

UMBRIEL_TEST(initialInaccessibleConfigStartsWithDefaults) {
  const TempConfigTree tree;
  tree.write("restricted/config.toml", "[drm]\nignored_devices = [\"/dev/dri/card0\"]\n");
  const std::filesystem::path restricted = tree.path("restricted");
  const std::filesystem::path configPath = restricted / "config.toml";
  std::filesystem::permissions(restricted, std::filesystem::perms::none);

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();
  store.load(configPath.c_str());
  std::filesystem::permissions(restricted, std::filesystem::perms::owner_all);
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(!store.config().drm.configured());
  CHECK(containsDiagnostic(store, "cannot inspect config file"));
}

UMBRIEL_TEST(defaultConfigLookupDoesNotSkipInaccessibleUserPolicy) {
  const TempConfigTree tree;
  const std::filesystem::path userHome = tree.path("user");
  const std::filesystem::path userConfig = userHome / "umbriel/config.toml";
  const std::filesystem::path systemDir = tree.path("system");
  tree.write("user/umbriel/config.toml", "[drm]\nignored_devices = [\"/dev/dri/card0\"]\n");
  tree.write("system/umbriel/config.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", userHome.string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", systemDir.string());
  std::filesystem::permissions(userConfig.parent_path(), std::filesystem::perms::none);

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();
  store.load(nullptr);
  std::filesystem::permissions(userConfig.parent_path(), std::filesystem::perms::owner_all);
  CHECK_EQ(store.rootPath(), userConfig);
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(store.config().layout.gap != 17);
  CHECK(containsDiagnostic(store, "cannot inspect config file"));
}

UMBRIEL_TEST(missingPolicyIncludeRequiresRootDrmIntentMarker) {
  const TempConfig file;
  file.write("[include]\nfiles = [\"" + file.includeName() + "\"]\n\n[drm]\n");

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();

  store.load(file.path().c_str());
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(!store.config().drm.configured());
  CHECK(store.missingIncludes());
  CHECK(containsDiagnostic(store, "cannot safely load DRM policy while an include is missing"));
}

UMBRIEL_TEST(missingOptionalPolicyIncludeRequiresRootDrmIntentMarker) {
  const TempConfig file;
  file.write("[include.optional]\nfiles = [\"" + file.includeName() + "\"]\n\n[drm]\n");

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();

  store.load(file.path().c_str());
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(!store.config().drm.configured());
  CHECK(!store.missingIncludes());
  CHECK(containsDiagnostic(store, "cannot safely load DRM policy while an include is missing"));
}

UMBRIEL_TEST(inaccessibleIncludeCannotBeTreatedAsMissing) {
  const TempConfigTree tree;
  tree.write("config.toml", "[include]\nfiles = [\"restricted/hardware.toml\"]\n");
  tree.write("restricted/hardware.toml", "[drm]\nignored_devices = [\"/dev/dri/card0\"]\n");
  const std::filesystem::path restricted = tree.path("restricted");
  std::filesystem::permissions(restricted, std::filesystem::perms::none);

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();
  store.load(tree.path("config.toml").c_str());
  std::filesystem::permissions(restricted, std::filesystem::perms::owner_all);
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(!store.config().drm.configured());
  CHECK(!store.missingIncludes());
  CHECK(containsDiagnostic(store, "cannot inspect included config file"));
}

UMBRIEL_TEST(initialMissingExplicitConfigStartsWithDefaults) {
  const TempConfig file;
  std::filesystem::remove(file.path());

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();

  store.load(file.path().c_str());
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(store.fileMissing());
  CHECK(containsDiagnostic(store, "config file not found"));
}

UMBRIEL_TEST(eventsLoadCanonicalLidCommands) {
  const TempConfig file;
  file.write(R"(
[events]
lid_close = "systemctl suspend"
lid_open = "notify-send awake"
)");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK_EQ(store.config().events.lidClose, std::string{"systemctl suspend"});
  CHECK_EQ(store.config().events.lidOpen, std::string{"notify-send awake"});
  CHECK(store.diagnostics().empty());
}

UMBRIEL_TEST(packagedAnimationDefaultsMatchCompiledDefaults) {
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(UMBRIEL_EXAMPLE_CONFIG, true);
  const umbriel::ConfigReloadResult result = store.reload();

  CHECK(result.success);
  CHECK(store.config().animation == umbriel::Config{}.animation);
}

UMBRIEL_TEST(effectPresetsClaimOnlyTheirKindsKeys) {
  const TempConfigTree tree;
  tree.write("pulse.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("glow.glsl", "vec4 cursor(vec2 uv) { return umbriel_sample(uv); }");
  tree.write(
      "config.toml",
      "[effects]\nmax_fps = 60\nin_capture = true\n"
      "[effects.preset.pulse]\nkind = \"border\"\nshader = \"pulse.glsl\"\npadding = 12\nspeed = 2.5\nanimated = "
      "false\n"
      "palette = true\nradius = 5\n"
      "[effects.preset.pulse.light]\nspread = 40\nintensity = 2\nthreshold = 0.25\n"
      "[effects.preset.glow]\nkind = \"cursor\"\nshader = \"glow.glsl\"\nradius = 96\npadding = 3\n"
  );
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto& effects = store.config().effects;
  CHECK_EQ(effects.maxFps, 60);
  CHECK(effects.inCapture);
  CHECK_EQ(effects.presets.size(), size_t{2});
  const umbriel::EffectPreset* pulse = umbriel::findEffectPreset(effects, "pulse");
  CHECK(pulse != nullptr);
  if (pulse != nullptr) {
    CHECK(pulse->kind == umbriel::EffectKind::Border);
    CHECK_EQ(pulse->padding, 12);
    CHECK(pulse->speed == 2.5F);
    CHECK(!pulse->animated);
    CHECK(pulse->palette);
    CHECK(pulse->light.has_value());
    if (pulse->light) {
      CHECK_EQ(pulse->light->spread, 40);
      CHECK(pulse->light->intensity == 2.0F);
      CHECK(pulse->light->threshold == 0.25F);
    }
    CHECK(pulse->shader.file == tree.path("pulse.glsl"));
    CHECK(!pulse->inert());
  }
  const umbriel::EffectPreset* glow = umbriel::findEffectPreset(effects, "glow");
  CHECK(glow != nullptr);
  if (glow != nullptr) {
    CHECK_EQ(glow->radius, 96);
  }
  CHECK(containsDiagnostic(store, "unknown key effects.preset.pulse.radius"));
  CHECK(containsDiagnostic(store, "unknown key effects.preset.glow.padding"));
  CHECK_EQ(std::ranges::count(store.watchPaths(), tree.path("pulse.glsl")), 1);
}

UMBRIEL_TEST(effectPresetsNeedAKindAndKeepTheirNameWithoutAShader) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(
      "[effects.preset.nokind]\nshader = \"x.glsl\"\n[effects.preset.missing]\nkind = \"screen\"\nshader = "
      "\"absent.glsl\"\n[effects.preset.off]\nkind = \"screen\"\n"
  );
  CHECK(store.reload().success);
  CHECK(umbriel::findEffectPreset(store.config().effects, "nokind") == nullptr);
  CHECK(containsDiagnostic(store, "ignoring effects.preset.nokind"));
  const umbriel::EffectPreset* missing = umbriel::findEffectPreset(store.config().effects, "missing");
  CHECK(missing != nullptr && missing->inert());
  CHECK(containsDiagnostic(store, "cannot read shader file"));
  CHECK(umbriel::findEffectPreset(store.config().effects, "off") == nullptr);
  CHECK(containsDiagnostic(store, "ignoring effects.preset.off ('off' is reserved)"));
}

UMBRIEL_TEST(effectSelectorsLoadAtEveryLevel) {
  const TempConfigTree tree;
  tree.write("a.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("w.glsl", "vec4 window(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("s.glsl", "vec4 screen(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("c.glsl", "vec4 cursor(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("o.glsl", "vec4 animation(vec2 uv) { return umbriel_sample(uv); }");
  tree.write(
      "config.toml",
      "[effects]\nborder = \"ring\"\nwindow = \"lines\"\nscreen = \"vig\"\ncursor = \"glow\"\n"
      "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\noverlay = \"lines\"\n"
      "[effects.preset.lines]\nkind = \"window\"\nshader = \"w.glsl\"\n"
      "[effects.preset.vig]\nkind = \"screen\"\nshader = \"s.glsl\"\n"
      "[effects.preset.glow]\nkind = \"cursor\"\nshader = \"c.glsl\"\n"
      "[effects.preset.open]\nkind = \"animation\"\nshader = \"o.glsl\"\n"
      "[[window_rule]]\nmatch.app_id = \"^foot$\"\nborder_effect = \"off\"\nwindow_effect = \"lines\"\n"
      "[output.\"HEADLESS-1\"]\nscreen_effect = \"off\"\n"
      "[animation.windows_in]\neffect = \"open\"\n"
      "[animation.windows_drag]\nphysics = true\nstiffness = 48.0\ndamping = 4.5\ncoupling = 120.0\n"
      "pointer_response = 1.5\nmax_displacement_px = 120.0\nsettle_after_pause_s = 0.4\n"
  );
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto& config = store.config();
  CHECK_EQ(config.effects.border, std::string("ring"));
  CHECK_EQ(config.effects.window, std::string("lines"));
  CHECK_EQ(config.effects.screen, std::string("vig"));
  CHECK_EQ(config.effects.cursor, std::string("glow"));
  CHECK_EQ(config.windowRules.size(), size_t{1});
  CHECK(config.windowRules[0].borderEffect == "off");
  CHECK(config.windowRules[0].windowEffect == "lines");
  CHECK_EQ(config.outputs.size(), size_t{1});
  CHECK(config.outputs[0].screenEffect == "off");
  CHECK_EQ(config.animation.windowsIn.effect, std::string("open"));
  CHECK(config.animation.windowsDrag.physics);
  CHECK_EQ(config.animation.windowsDrag.stiffness, 48.0);
  CHECK_EQ(config.animation.windowsDrag.damping, 4.5);
  CHECK_EQ(config.animation.windowsDrag.coupling, 120.0);
  CHECK_EQ(config.animation.windowsDrag.pointerResponse, 1.5);
  CHECK_EQ(config.animation.windowsDrag.maxDisplacementPx, 120.0);
  CHECK_EQ(config.animation.windowsDrag.settleAfterPauseS, 0.4);
  CHECK(!containsDiagnostic(store, "unknown key"));
  const umbriel::EffectPreset* ring = umbriel::findEffectPreset(config.effects, "ring");
  CHECK(ring != nullptr && ring->overlay == "lines");
}

UMBRIEL_TEST(backdropRulesLoadDisableAndRejectOtherKinds) {
  const TempConfigTree tree;
  tree.write("glass.glsl", "vec4 backdrop(vec2 uv) { return umbriel_sample(uv); }");
  const std::string presets = "[effects.preset.glass]\nkind = 'backdrop'\nshader = 'glass.glsl'\n"
                              "[effects.preset.lines]\nkind = 'window'\n";
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  for (const std::string_view selector : {"glass", "off", "", "lines", "missing"}) {
    tree.write("config.toml", presets + "[[window_rule]]\nbackdrop_effect = '" + std::string(selector) + "'\n");
    CHECK(store.reload().success);
    CHECK_EQ(store.config().windowRules.size(), size_t{1});
    const auto& rule = store.config().windowRules.at(0);
    if (selector == "lines" || selector == "missing") {
      CHECK(!rule.backdropEffect);
      CHECK(containsDiagnostic(store, "backdrop_effect"));
    } else {
      CHECK(rule.backdropEffect == selector);
      CHECK(!containsDiagnostic(store, "backdrop_effect"));
    }
    CHECK(!containsDiagnostic(store, "unknown key"));
  }
  const auto* preset = umbriel::findEffectPreset(store.config().effects, "glass");
  CHECK(preset != nullptr && preset->kind == umbriel::EffectKind::Backdrop && !preset->inert());
  tree.write(
      "config.toml",
      presets
          + "[effects]\nbackdrop = 'glasses'\n"
            "[effects.pool.glasses]\nkind = 'backdrop'\nchoose = ['glass', 'lines']\n"
            "[[window_rule]]\nbackdrop_effect = 'glasses'\n"
            "[keybinds]\n'Alt+W' = 'effect-backdrop-cycle glasses'\n"
            "'Alt+E' = 'effect-window-cycle glasses'\n"
  );
  CHECK(store.reload().success);
  const auto& cfg = store.config();
  const auto* pool = umbriel::findEffectPool(cfg.effects, "glasses");
  CHECK(pool != nullptr && pool->kind == umbriel::EffectKind::Backdrop);
  CHECK(pool != nullptr && pool->members == std::vector<std::string>{"glass"});
  CHECK(cfg.effects.backdrop == "glasses");
  CHECK(cfg.windowRules.at(0).backdropEffect == "glasses");
  CHECK(cfg.keybinds.size() == 1 && cfg.keybinds.front().action == umbriel::KeybindAction::EffectBackdropCycle);
  CHECK(containsDiagnostic(store, "not a window pool"));
  tree.write("config.toml", presets + "[[window_rule]]\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules.at(0).backdropEffect);
  CHECK(!containsDiagnostic(store, "unknown key"));
}

UMBRIEL_TEST(windowRuleBorderEffectUnfocusedAcceptsOnlyBooleans) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write(
      "[[window_rule]]\nborder_effect_unfocused = true\n"
      "[[window_rule]]\nborder_effect_unfocused = false\n"
      "[[window_rule]]\nopacity = 0.9\n"
      "[[window_rule]]\nborder_effect_unfocused = \"audio\"\n"
  );
  CHECK(store.reload().success);
  const auto& rules = store.config().windowRules;
  CHECK_EQ(rules.size(), size_t{4});
  if (rules.size() != 4) {
    return;
  }
  CHECK(rules[0].borderUnfocused == true);
  CHECK(rules[1].borderUnfocused == false);
  CHECK(!rules[2].borderUnfocused.has_value());
  CHECK(!rules[3].borderUnfocused.has_value());
  CHECK(containsDiagnostic(store, "border_effect_unfocused"));
  CHECK(!containsDiagnostic(store, "unknown key"));
}

UMBRIEL_TEST(windowsDragTuningDefaultsAndBounds) {
  {
    const TempConfigTree tree;
    tree.write("config.toml", "[animation.windows_drag]\nphysics = true\n");
    ConfigStore& store = umbriel::configStore();
    store.setRootPath(tree.path("config.toml"), true);
    CHECK(store.reload().success);
    // The simulation's shipped values.
    CHECK_EQ(store.config().animation.windowsDrag.stiffness, 36.0);
    CHECK_EQ(store.config().animation.windowsDrag.damping, 6.5);
    CHECK_EQ(store.config().animation.windowsDrag.coupling, 100.0);
    CHECK_EQ(store.config().animation.windowsDrag.pointerResponse, 2.0);
    CHECK_EQ(store.config().animation.windowsDrag.maxDisplacementPx, 200.0);
    CHECK_EQ(store.config().animation.windowsDrag.settleAfterPauseS, 0.25);
    CHECK(!containsDiagnostic(store, "unknown key"));
  }
  {
    const TempConfigTree tree;
    tree.write(
        "config.toml",
        "[animation.windows_drag]\nstiffness = 20000.0\ndamping = -1.0\ncoupling = 20000.0\n"
        "pointer_response = 50.0\nmax_displacement_px = 0.0\nsettle_after_pause_s = 60.0\n"
    );
    ConfigStore& store = umbriel::configStore();
    store.setRootPath(tree.path("config.toml"), true);
    CHECK(store.reload().success);
    const auto& drag = store.config().animation.windowsDrag;
    CHECK_EQ(drag.stiffness, 10000.0);
    CHECK_EQ(drag.damping, 1.0);
    CHECK_EQ(drag.coupling, 10000.0);
    CHECK_EQ(drag.pointerResponse, 10.0);
    CHECK_EQ(drag.maxDisplacementPx, 1.0);
    CHECK_EQ(drag.settleAfterPauseS, 5.0);
    CHECK(containsDiagnostic(store, "out of range, clamped"));
  }
  {
    // The floors keep a released drag terminating: zero stiffness or damping
    // never settles, and a sub-frame settle pause disables the physics.
    const TempConfigTree tree;
    tree.write(
        "config.toml", "[animation.windows_drag]\nstiffness = 0.0\ndamping = 0.0\nsettle_after_pause_s = 0.01\n"
    );
    ConfigStore& store = umbriel::configStore();
    store.setRootPath(tree.path("config.toml"), true);
    CHECK(store.reload().success);
    const auto& drag = store.config().animation.windowsDrag;
    CHECK_EQ(drag.stiffness, 1.0);
    CHECK_EQ(drag.damping, 1.0);
    CHECK_EQ(drag.settleAfterPauseS, 0.1);
    CHECK(containsDiagnostic(store, "out of range, clamped"));
  }
}

// The cast selector takes screen presets and pools like effects.screen; an output can name its own or opt out with
// "off", and a selector of the wrong kind is dropped instead of running a border shader over a shared screen.
UMBRIEL_TEST(screenCastSelectorsLoad) {
  const TempConfigTree tree;
  tree.write("s.glsl", "vec4 screen(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("b.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write(
      "config.toml",
      "[effects]\nscreen_cast = \"casts\"\n"
      "[effects.preset.wisps]\nkind = \"screen\"\nshader = \"s.glsl\"\n"
      "[effects.preset.ring]\nkind = \"border\"\nshader = \"b.glsl\"\n"
      "[effects.pool.casts]\nkind = \"screen\"\nchoose = [\"wisps\"]\n"
      "[output.\"HEADLESS-1\"]\nscreen_cast_effect = \"wisps\"\n"
      "[output.\"HEADLESS-2\"]\nscreen_cast_effect = \"off\"\n"
      "[output.\"HEADLESS-3\"]\nscreen_cast_effect = \"ring\"\n"
  );
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto& config = store.config();
  CHECK_EQ(config.effects.screenCast, std::string("casts"));
  CHECK_EQ(config.outputs.size(), size_t{3});
  if (config.outputs.size() != 3) {
    return;
  }
  CHECK(config.outputs[0].screenCastEffect == "wisps");
  CHECK(config.outputs[1].screenCastEffect == "off");
  CHECK(!config.outputs[2].screenCastEffect);
  CHECK(containsDiagnostic(
      store, "ignoring output.HEADLESS-3.screen_cast_effect (effect 'ring' is a border preset, not a screen preset)"
  ));
}

UMBRIEL_TEST(effectReferencesAreValidatedAfterEverySectionIsRead) {
  const TempConfigTree tree;
  tree.write("a.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write(
      "config.toml",
      // Forward reference: the selector precedes the preset in the file and the preset comes from an include.
      "[effects]\nborder = \"ring\"\nwindow = \"ring\"\nscreen = \"nope\"\n"
      "[include]\nfiles = [\"presets.toml\"]\n"
      "[[window_rule]]\nmatch.app_id = \"^foot$\"\nborder_effect = \"nope\"\nwindow_effect = \"\"\n"
      "[output.\"HEADLESS-1\"]\nscreen_effect = \"ring\"\n"
      "[animation.windows_out]\neffect = \"ring\"\n"
  );
  tree.write(
      "presets.toml",
      "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\noverlay = \"nope\"\n"
      "[effects.preset.ring2]\nkind = \"border\"\nshader = \"a.glsl\"\noverlay = \"ring\"\n"
  );
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto& config = store.config();
  CHECK_EQ(config.effects.border, std::string("ring"));
  CHECK(config.effects.window.empty());
  CHECK(containsDiagnostic(store, "ignoring effects.window (effect 'ring' is a border preset, not a window preset)"));
  CHECK(config.effects.screen.empty());
  CHECK(containsDiagnostic(store, "ignoring effects.screen (unknown effect 'nope')"));
  CHECK_EQ(config.windowRules.size(), size_t{1});
  CHECK_EQ(config.outputs.size(), size_t{1});
  if (config.windowRules.size() != 1 || config.outputs.size() != 1) {
    return;
  }
  CHECK(!config.windowRules[0].borderEffect);
  CHECK(config.windowRules[0].windowEffect == "");
  CHECK(!config.outputs[0].screenEffect);
  CHECK(containsDiagnostic(
      store, "ignoring output.HEADLESS-1.screen_effect (effect 'ring' is a border preset, not a screen preset)"
  ));
  CHECK(config.animation.windowsOut.effect.empty());
  CHECK(containsDiagnostic(
      store, "ignoring animation.windows_out.effect (effect 'ring' is a border preset, not an animation preset)"
  ));
  const umbriel::EffectPreset* ring = umbriel::findEffectPreset(config.effects, "ring");
  CHECK(ring != nullptr && ring->overlay.empty());
  CHECK(containsDiagnostic(store, "ignoring effects.preset.ring.overlay (unknown effect 'nope')"));
  // An overlay must name a window preset: a border preset is the wrong kind.
  const umbriel::EffectPreset* ring2 = umbriel::findEffectPreset(config.effects, "ring2");
  CHECK(ring2 != nullptr && ring2->overlay.empty());
  CHECK(containsDiagnostic(
      store, "ignoring effects.preset.ring2.overlay (effect 'ring' is a border preset, not a window preset)"
  ));
}

UMBRIEL_TEST(effectPaletteFollowsTheColorsSectionOrder) {
  umbriel::Config config;
  config.colors.accentPrimary = {1, 0, 0, 1};
  config.colors.accentSecondary = {0, 1, 0, 1};
  config.colors.warning = {0, 0, 1, 1};
  config.colors.error = {1, 1, 0, 1};
  const auto palette = umbriel::effectPalette(config.colors);
  CHECK(palette[0] == config.colors.accentPrimary);
  CHECK(palette[1] == config.colors.accentSecondary);
  CHECK(palette[2] == config.colors.warning);
  CHECK(palette[3] == config.colors.error);
}

UMBRIEL_TEST(effectReloadsFlagOnlyEffectDependentState) {
  const TempConfigTree tree;
  tree.write("a.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write(
      "config.toml",
      "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\n[effects]\nborder = \"ring\"\n"
      "[output.\"HEADLESS-1\"]\nenabled = true\n"
  );
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto same = store.reload();
  CHECK(same.success);
  CHECK(!same.effects.effects);
  CHECK(!same.effects.any());
  tree.write("a.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv) * 0.5; }");
  const auto edited = store.reload();
  CHECK(edited.success);
  CHECK(edited.effects.effects);
  CHECK(edited.change.effects);
  CHECK(!edited.effects.animation);
  tree.write(
      "config.toml",
      "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\n[effects]\nborder = \"ring\"\n"
      "[output.\"HEADLESS-1\"]\nenabled = true\nscreen_effect = \"off\"\n"
  );
  const auto output = store.reload();
  CHECK(output.success);
  CHECK(output.effects.effects);
  CHECK(!output.effects.outputState);
  CHECK_EQ(output.effects.summary(), std::string("effects"));
}

UMBRIEL_TEST(effectSelectorNonStringValueWarnsAndLeavesSettingUnset) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[[window_rule]]\nmatch.app_id = \"^foot$\"\nborder_effect = 3\n");
  CHECK(store.reload().success);
  const auto& config = store.config();
  CHECK_EQ(config.windowRules.size(), size_t{1});
  if (config.windowRules.size() != 1) {
    return;
  }
  CHECK(!config.windowRules[0].borderEffect);
}

UMBRIEL_TEST(effectSelectorOnADroppedWindowRuleRecordsNoReference) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[[window_rule]]\nmatch.app_id = \"[\"\nborder_effect = \"off\"\n");
  CHECK(store.reload().success);
  const auto& config = store.config();
  CHECK(config.windowRules.empty());
  CHECK(!containsDiagnostic(store, "border_effect"));
}

UMBRIEL_TEST(duplicateOutputSectionDoesNotCorruptASurvivingScreenEffectReference) {
  const TempConfigTree tree;
  tree.write("vig.glsl", "vec4 screen(vec2 uv) { return umbriel_sample(uv); }");
  tree.write(
      "config.toml",
      "[effects.preset.vig]\nkind = \"screen\"\nshader = \"vig.glsl\"\n"
      "[output.\"DP-1\"]\nscreen_effect = \"nope\"\n"
      "[output.\"HDMI-A-1\"]\nscreen_effect = \"vig\"\n"
      "[output.\"dp-1\"]\nenabled = true\n"
  );
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto& config = store.config();
  CHECK_EQ(config.outputs.size(), size_t{2});
  const auto hdmi =
      std::ranges::find_if(config.outputs, [](const umbriel::OutputRule& rule) { return rule.name == "HDMI-A-1"; });
  CHECK(hdmi != config.outputs.end());
  if (hdmi != config.outputs.end()) {
    CHECK(hdmi->screenEffect == "vig");
  }
  CHECK(containsDiagnostic(store, "duplicate output section 'dp-1'"));
  // The discarded DP-1 section's own screen_effect setting is superseded along with the rest of the section: it is
  // never validated, so it produces no warning of its own.
  CHECK(!containsDiagnostic(store, "screen_effect (unknown effect 'nope')"));
}

UMBRIEL_TEST(duplicateEffectPresetsAcrossIncludesAreRejected) {
  const TempConfigTree tree;
  tree.write("a.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("theme.toml", "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\n");
  tree.write("config.toml", "[include]\nfiles = [\"theme.toml\"]\n[effects]\nborder = \"ring\"\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const uint64_t generation = store.generation();
  const umbriel::Config previous = store.config();

  tree.write(
      "config.toml",
      "[include]\nfiles = [\"theme.toml\"]\n[effects]\nborder = \"ring\"\n"
      "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\npadding = 4\n"
  );
  const auto duplicate = store.reload();
  CHECK(!duplicate.success);
  CHECK(containsDiagnostic(store, "effects.preset.ring is also defined in"));
  CHECK(containsDiagnostic(store, "theme.toml"));
  CHECK(store.config() == previous);
  CHECK_EQ(store.generation(), generation);
}

UMBRIEL_TEST(initialDuplicateEffectPresetsKeepCompatibilityDefaults) {
  const TempConfigTree tree;
  const std::string preset = "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\n";
  tree.write("a.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("theme.toml", preset);
  tree.write("config.toml", "[include]\nfiles = [\"theme.toml\"]\n" + preset);

  ConfigStore& store = umbriel::configStore();
  const uint64_t generation = store.generation();

  store.load(tree.path("config.toml").c_str());
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(store.config().effects.presets.empty());
  CHECK(std::ranges::any_of(store.diagnostics(), [](const ConfigDiagnostic& diagnostic) {
    return diagnostic.severity == ConfigDiagnostic::Severity::Error
        && diagnostic.message.contains("effects.preset.ring is also defined in");
  }));
}

UMBRIEL_TEST(duplicateEffectPresetsInSiblingIncludesNameTheFirstSibling) {
  const TempConfigTree tree;
  const std::string preset = "[effects.preset.ring]\nkind = \"border\"\nshader = \"a.glsl\"\n";
  tree.write("a.glsl", "vec4 border(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("first.toml", preset);
  tree.write("second.toml", preset);
  tree.write("config.toml", "[include]\nfiles = [\"first.toml\", \"second.toml\"]\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(!store.reload().success);
  const auto isDuplicate = [](const ConfigDiagnostic& diagnostic) {
    return diagnostic.message.contains("is also defined in");
  };
  CHECK_EQ(std::ranges::count_if(store.diagnostics(), isDuplicate), std::ptrdiff_t{1});
  const auto duplicate = std::ranges::find_if(store.diagnostics(), isDuplicate);
  CHECK(duplicate != store.diagnostics().end());
  if (duplicate == store.diagnostics().end()) {
    return;
  }
  CHECK(duplicate->severity == ConfigDiagnostic::Severity::Error);
  CHECK(duplicate->message.contains(tree.path("first.toml").string() + ":1:"));
  CHECK(duplicate->file.ends_with("second.toml"));
}

UMBRIEL_TEST(bundledEffectPresetsDefineWithoutSelecting) {
  const TempConfigTree tree;
  std::string includes = "[include]\nfiles = [\n";
  for (const char* effect :
       {"animation/reveal", "animation/squash", "border/pulse", "window/scanlines", "screen/vignette", "cursor/glow"}) {
    includes += std::format("  \"{}/examples/effects/{}/effect.toml\",\n", UMBRIEL_SOURCE_ROOT, effect);
  }
  includes += "]\n";
  tree.write("config.toml", includes);
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  CHECK(!containsDiagnostic(store, "unknown key"));
  CHECK(!containsDiagnostic(store, "cannot read shader"));
  const auto& effects = store.config().effects;
  CHECK_EQ(effects.presets.size(), size_t{6});
  CHECK(effects.border.empty() && effects.window.empty() && effects.screen.empty() && effects.cursor.empty());
  const umbriel::EffectPreset* pulse = umbriel::findEffectPreset(effects, "pulse");
  CHECK(pulse != nullptr && pulse->kind == umbriel::EffectKind::Border && pulse->light.has_value());
  const umbriel::EffectPreset* glow = umbriel::findEffectPreset(effects, "glow");
  CHECK(glow != nullptr && glow->kind == umbriel::EffectKind::Cursor && glow->radius > 0);
}

UMBRIEL_TEST(effectPoolsPreserveDeclarationsAcrossNestedIncludesAndValidateMembersSafely) {
  const TempConfigTree tree;
  tree.write("nested.toml", R"(
[effects.preset.zulu]
kind = 'window'
[effects.preset.alpha]
kind = 'window'
[effects.preset.'bad/name']
kind = 'window'
[effects.pool.zpool]
kind = 'window'
choose = ['zulu', 'missing', 'alpha', 'zulu', 2, '', 'off', 'apool', 'border', 'root']
selection = 'round_robin'
[effects.pool.apool]
kind = 'window'
choose = []
)");
  tree.write("middle.toml", R"(
[include]
files = ['nested.toml']
[effects.preset.middle]
kind = 'window'
[effects.pool.middle]
kind = 'window'
choose = ['zulu']
[effects.pool.mpool]
kind = 'window'
choose = ['root']
selection = 'random'
)");
  tree.write("config.toml", R"(
[include]
files = ['middle.toml']
[effects]
window = 'zpool'
[effects.preset.root]
kind = 'window'
[effects.preset.border]
kind = 'border'
overlay = 'zpool'
[effects.pool.rpool]
kind = 'window'
choose = ['alpha']
[[window_rule]]
match.app_id = '^test$'
window_effect = 'mpool'
[animation.windows_in]
effect = 'zpool'
)");
  auto& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto& effects = store.config().effects;
  std::vector<std::string> presets;
  presets.reserve(effects.presets.size());
  for (const auto& preset : effects.presets) {
    presets.push_back(preset.name);
  }
  CHECK(presets == std::vector<std::string>({"zulu", "alpha", "middle", "root", "border"}));
  std::vector<std::string> pools;
  pools.reserve(effects.pools.size());
  for (const auto& pool : effects.pools) {
    pools.push_back(pool.name);
  }
  CHECK(pools == std::vector<std::string>({"zpool", "apool", "mpool", "rpool"}));
  const auto* zpool = umbriel::findEffectPool(effects, "zpool");
  CHECK(zpool != nullptr);
  if (zpool) {
    CHECK(zpool->members == std::vector<std::string>({"zulu", "alpha", "root"}));
    CHECK(zpool->selection == umbriel::EffectSelectionPolicy::RoundRobin);
  }
  CHECK_EQ(effects.window, std::string("zpool"));
  CHECK(store.config().windowRules[0].windowEffect == "mpool");
  CHECK(store.config().animation.windowsIn.effect.empty());
  CHECK(umbriel::findEffectPreset(effects, "border")->overlay.empty());
  CHECK(containsDiagnostic(store, "duplicate member"));
  CHECK(containsDiagnostic(store, "a preset is required"));
  CHECK(containsDiagnostic(store, "action delimiter; rename"));
  CHECK(containsDiagnostic(store, "pool is inert"));
  CHECK(std::ranges::any_of(store.diagnostics(), [&](const auto& diagnostic) {
    return diagnostic.message.contains("ignoring effects.pool.middle")
        && diagnostic.message.contains(tree.path("middle.toml").string())
        && diagnostic.file == tree.path("middle.toml").string()
        && diagnostic.line > 0;
  }));
}

UMBRIEL_TEST(effectPoolRequiredFieldsAndNamesRejectMalformedDeclarations) {
  const TempConfig file;
  file.write(R"(
[effects.pool.no_kind]
choose = []
[effects.pool.animation]
kind = 'animation'
choose = []
[effects.pool.wrong_kind_type]
kind = 2
choose = []
[effects.pool.no_choose]
kind = 'border'
[effects.pool.wrong_choose]
kind = 'border'
choose = 'ring'
[effects.pool.wrong_choose_table]
kind = 'border'
choose = { member = 'ring' }
[effects.pool.wrong_policy]
kind = 'border'
choose = []
selection = 'round-robin'
[effects.pool.wrong_policy_type]
kind = 'border'
choose = []
selection = 42
[effects.pool.off]
kind = 'border'
choose = []
[effects.pool.'']
kind = 'border'
choose = []
[effects.pool.'bad/name']
kind = 'border'
choose = []
[effects.preset.'']
kind = 'border'
[effects.preset.'bad/name']
kind = 'border'
[effects.pool.empty]
kind = 'border'
choose = []
[effects.pool.invalid_members]
kind = 'border'
choose = ['missing', 'off', '', false]
[effects]
border = 'invalid_members'
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  const auto& effects = store.config().effects;
  CHECK_EQ(effects.pools.size(), size_t{2});
  CHECK(effects.presets.empty());
  CHECK_EQ(effects.border, std::string("invalid_members"));
  for (const auto& pool : effects.pools) {
    CHECK(pool.members.empty());
    CHECK(pool.selection == umbriel::EffectSelectionPolicy::UnusedFirst);
  }
  CHECK(containsDiagnostic(store, "choose is required and must be an array"));
  CHECK(containsDiagnostic(store, "selection must be unused_first|round_robin|random"));
  CHECK(containsDiagnostic(store, "effect names must not be empty"));
}

UMBRIEL_TEST(effectPoolSelectorsWorkForScreenCursorAndOutputRules) {
  const TempConfig file;
  file.write(R"(
[effects]
screen = 'screens'
cursor = 'cursors'
[effects.preset.screen]
kind = 'screen'
[effects.preset.cursor]
kind = 'cursor'
[effects.pool.screens]
kind = 'screen'
choose = ['screen']
[effects.pool.cursors]
kind = 'cursor'
choose = ['cursor']
[output.HEADLESS-1]
screen_effect = 'screens'
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().effects.screen, std::string("screens"));
  CHECK_EQ(store.config().effects.cursor, std::string("cursors"));
  CHECK(store.config().outputs[0].screenEffect == "screens");
}

UMBRIEL_TEST(duplicateEffectPoolsRejectReloadAndNameBothLocations) {
  const TempConfigTree tree;
  tree.write("theme.toml", "[effects.pool.shared]\nkind = 'border'\nchoose = []\n");
  tree.write("config.toml", "[include]\nfiles = ['theme.toml']\n");
  auto& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto previous = store.config();
  tree.write("config.toml", "[include]\nfiles = ['theme.toml']\n[effects.pool.shared]\nkind = 'border'\nchoose = []\n");
  CHECK(!store.reload().success);
  CHECK(store.config() == previous);
  CHECK(std::ranges::any_of(store.diagnostics(), [&](const auto& diagnostic) {
    return diagnostic.severity == ConfigDiagnostic::Severity::Error
        && diagnostic.file == tree.path("config.toml").string()
        && diagnostic.message.contains("effects.pool.shared is also defined in")
        && diagnostic.message.contains(tree.path("theme.toml").string());
  }));
}

UMBRIEL_TEST(effectPoolCollisionAcrossIncludesKeepsPresetRegardlessOfDeclarationOrder) {
  const TempConfigTree tree;
  for (bool poolFirst : {false, true}) {
    const std::string preset = "[effects.preset.shared]\nkind = 'window'\n";
    const std::string pool = "[effects.pool.shared]\nkind = 'window'\nchoose = []\n";
    tree.write("theme.toml", poolFirst ? pool : preset);
    tree.write(
        "config.toml", "[include]\nfiles = ['theme.toml']\n[effects]\nwindow = 'shared'\n" + (poolFirst ? preset : pool)
    );
    auto& store = umbriel::configStore();
    store.setRootPath(tree.path("config.toml"), true);
    CHECK(store.reload().success);
    CHECK(umbriel::findEffectPreset(store.config().effects, "shared") != nullptr);
    CHECK(umbriel::findEffectPool(store.config().effects, "shared") == nullptr);
    CHECK_EQ(store.config().effects.window, std::string("shared"));
    CHECK(containsDiagnostic(store, "preset with this name declared at"));
  }
}

UMBRIEL_TEST(effectActionReferencesValidateKindsPoolsAndDisabledCorners) {
  TempConfig file;
  file.write(R"(
[effects.preset.window]
kind = 'window'
[effects.preset.border]
kind = 'border'
[effects.pool.windows]
kind = 'window'
choose = ['window']
[keybinds]
'Mod+F1' = 'effect-window-set window'
'Mod+F2' = 'effect-window-set windows'
'Mod+F3' = 'effect-window-cycle windows'
'Mod+F4' = 'effect-window-set missing'
'Mod+F5' = 'effect-window-set border'
'Mod+F6' = 'effect-window-cycle window'
'Mod+F7' = 'effect-window-set off'
'Mod+F8' = 'effect-window-cycle'
'submap[effects],F9' = 'effect-window-set missing'
'Mod+F10' = 'effect-window-set window'
'Mod+f10' = 'effect-window-set missing'
[hot_corners.top_left]
enabled = false
action = 'effect-screen-set window'
[hot_corners.top_right]
enabled = true
action = 'effect-window-cycle windows'
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+F4'"));
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+F5'"));
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+F6'"));
  CHECK(containsDiagnostic(store, "ignoring keybind 'submap[effects],F9'"));
  CHECK(containsDiagnostic(store, "ignoring hot_corners.top_left.action"));
  CHECK(!store.config().hotCorners.corners[0].action);
  CHECK(store.config().hotCorners.corners[1].action.has_value());
  size_t valid = 0;
  for (const auto& bind : store.config().keybinds) {
    if (bind.action == umbriel::KeybindAction::EffectWindowSet
        || bind.action == umbriel::KeybindAction::EffectWindowCycle) {
      ++valid;
      const auto reference = umbriel::effectActionReference(bind);
      CHECK(!reference || reference->name == "window" || reference->name == "windows");
    }
  }
  // Six, not five: a rejected spelling of a chord leaves its valid spelling bound, as every other rejected bind does.
  CHECK_EQ(valid, size_t{6});
  CHECK(containsDiagnostic(store, "ignoring keybind 'Mod+f10'"));
  CHECK(std::ranges::any_of(store.diagnostics(), [&](const auto& diagnostic) {
    return diagnostic.file == file.path().string() && diagnostic.message.contains("Mod+F4");
  }));
}

UMBRIEL_TEST(replacedEffectActionsLeaveNoReferencesOrDiagnostics) {
  TempConfig file;
  file.writeInclude(R"(
[keybinds]
'Mod+F1' = 'effect-window-set missing'
[hot_corners.top_left]
action = 'effect-cursor-set missing'
)");
  file.write("[include]\nfiles = ['" + file.includeName() + "']\n" + R"(
[effects.preset.window]
kind = 'window'
[keybinds]
'Mod+F1' = 'effect-window-set window'
[hot_corners.top_left]
enabled = false
action = 'effect-window-set window'
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(!containsDiagnostic(store, "missing"));
  CHECK(store.config().hotCorners.corners[0].action.has_value());
  CHECK(umbriel::effectActionReference(*store.config().hotCorners.corners[0].action)->name == "window");
}

UMBRIEL_TEST(replaceAdoptsTheNewFileAndPinsLaterReloadsToIt) {
  const TempConfigTree tree;
  tree.write("old.toml", "[layout]\ngap = 17\n");
  tree.write("new.toml", "[layout]\ngap = 23\n");

  ConfigStore& store = umbriel::configStore();
  store.load(tree.path("old.toml").c_str());
  const uint64_t generation = store.generation();

  std::string errors;
  const umbriel::ConfigReloadResult result = store.replace(tree.path("new.toml"), errors);

  CHECK(result.success);
  CHECK(errors.empty());
  CHECK_EQ(store.rootPath(), tree.path("new.toml"));
  CHECK_EQ(store.config().layout.gap, 23);
  CHECK_EQ(store.generation(), generation + 1);
  CHECK(std::ranges::find(store.watchPaths(), tree.path("new.toml")) != store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), tree.path("old.toml")) == store.watchPaths().end());

  tree.write("new.toml", "[layout]\ngap = 31\n");
  tree.write("old.toml", "[layout]\ngap = 99\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.rootPath(), tree.path("new.toml"));
  CHECK_EQ(store.config().layout.gap, 31);
}

UMBRIEL_TEST(replaceMovesTheWatchSetToTheNewFileAndItsIncludes) {
  const TempConfigTree tree;
  tree.write("old_inc.toml", "[layout]\ngap = 5\n");
  tree.write("old_config.toml", "[include]\nfiles = [\"old_inc.toml\"]\n");
  tree.write("new_inc.toml", "[layout]\ngap = 6\n");
  tree.write("new_config.toml", "[include]\nfiles = [\"new_inc.toml\"]\n");

  ConfigStore& store = umbriel::configStore();
  store.load(tree.path("old_config.toml").c_str());
  CHECK(std::ranges::find(store.watchPaths(), tree.path("old_config.toml")) != store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), tree.path("old_inc.toml")) != store.watchPaths().end());

  std::string errors;
  CHECK(store.replace(tree.path("new_config.toml"), errors).success);

  CHECK_EQ(store.config().layout.gap, 6);
  CHECK(std::ranges::find(store.watchPaths(), tree.path("new_config.toml")) != store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), tree.path("new_inc.toml")) != store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), tree.path("old_config.toml")) == store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), tree.path("old_inc.toml")) == store.watchPaths().end());
}

UMBRIEL_TEST(replaceAcceptsAFileThatOnlyProducesWarnings) {
  const TempConfigTree tree;
  tree.write("live.toml", "[layout]\ngap = 17\n");
  tree.write("warn.toml", "invalid_key = true\n[layout]\ngap = 23\n");

  ConfigStore& store = umbriel::configStore();
  store.load(tree.path("live.toml").c_str());

  std::string errors;
  const umbriel::ConfigReloadResult result = store.replace(tree.path("warn.toml"), errors);

  CHECK(result.success);
  CHECK(errors.empty());
  CHECK_EQ(store.rootPath(), tree.path("warn.toml"));
  CHECK_EQ(store.config().layout.gap, 23);
  CHECK(containsDiagnostic(store, "unknown key invalid_key"));
}

UMBRIEL_TEST(replaceRejectsAMissingFileAndLeavesTheLiveStateUntouched) {
  const TempConfigTree tree;
  tree.write("live.toml", "[layout]\ngap = 17\n");
  const std::filesystem::path missing = tree.path("missing.toml");

  ConfigStore& store = umbriel::configStore();
  store.load(tree.path("live.toml").c_str());
  const uint64_t generation = store.generation();

  std::string errors;
  const umbriel::ConfigReloadResult result = store.replace(missing, errors);

  CHECK(!result.success);
  CHECK(errors.contains("config file not found: " + missing.string()));
  CHECK_EQ(store.config().layout.gap, 17);
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.rootPath(), tree.path("live.toml"));
  CHECK(std::ranges::find(store.watchPaths(), tree.path("live.toml")) != store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), missing) == store.watchPaths().end());

  // The original file still drives reloads.
  tree.write("live.toml", "[layout]\ngap = 19\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.rootPath(), tree.path("live.toml"));
  CHECK_EQ(store.config().layout.gap, 19);
}

UMBRIEL_TEST(replaceRejectsABrokenFileAndLeavesTheLiveStateUntouched) {
  const TempConfigTree tree;
  tree.write("live.toml", "[layout]\ngap = 17\n");
  tree.write("broken.toml", "[layout\n");

  ConfigStore& store = umbriel::configStore();
  store.load(tree.path("live.toml").c_str());
  const uint64_t generation = store.generation();

  std::string errors;
  const umbriel::ConfigReloadResult malformed = store.replace(tree.path("broken.toml"), errors);

  CHECK(!malformed.success);
  CHECK(!errors.empty());
  CHECK_EQ(store.config().layout.gap, 17);
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.missingIncludes(), false);
  CHECK_EQ(store.fileMissing(), false);
  CHECK_EQ(store.rootPath(), tree.path("live.toml"));
  CHECK(std::ranges::find(store.watchPaths(), tree.path("live.toml")) != store.watchPaths().end());
  CHECK(std::ranges::find(store.watchPaths(), tree.path("broken.toml")) == store.watchPaths().end());
}

UMBRIEL_TEST(replaceRejectsSemanticErrorsAndPreservesTheLiveState) {
  const TempConfigTree tree;
  tree.write("live.toml", "unknown_key = true\n[include]\nfiles = [\"pending.toml\"]\n[layout]\ngap = 17\n");
  tree.write("rejected_inc.toml", "[layout]\ngap = 80\n");
  tree.write("invalid.toml", "[include]\nfiles = [\"rejected_inc.toml\"]\n[[workspace]]\nname = \"chat\"\nindex = 3\n");

  ConfigStore& store = umbriel::configStore();
  store.load(tree.path("live.toml").c_str());
  CHECK(store.missingIncludes());
  const auto previousConfig = store.config();
  const auto previousDiagnostics = store.diagnostics();
  const auto previousWatchPaths = store.watchPaths();
  const uint64_t generation = store.generation();

  std::string errors;
  const umbriel::ConfigReloadResult result = store.replace(tree.path("invalid.toml"), errors);

  CHECK(!result.success);
  CHECK(errors.contains(tree.path("invalid.toml").string()));
  CHECK(store.config() == previousConfig);
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.rootPath(), tree.path("live.toml"));
  CHECK(store.missingIncludes());
  CHECK(!store.fileMissing());
  CHECK(store.watchPaths() == previousWatchPaths);
  CHECK(
      std::ranges::equal(
          store.diagnostics(), previousDiagnostics,
          [](const ConfigDiagnostic& current, const ConfigDiagnostic& previous) {
            return current.severity == previous.severity
                && current.message == previous.message
                && current.file == previous.file
                && current.line == previous.line
                && current.column == previous.column;
          }
      )
  );

  tree.write("live.toml", "[layout]\ngap = 19\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.rootPath(), tree.path("live.toml"));
  CHECK_EQ(store.config().layout.gap, 19);
}

UMBRIEL_TEST(replaceRejectionRestoresPendingMissingIncludes) {
  const TempConfig file;
  file.write("[include]\nfiles = [\"" + file.includeName() + "\"]\n");

  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  store.load(file.path().c_str());
  const uint64_t generation = store.generation();
  CHECK(store.missingIncludes());

  std::string errors;
  CHECK(!store.replace(file.path().parent_path() / "no-such-config.toml", errors).success);

  CHECK(store.missingIncludes());
  CHECK(!errors.empty());
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.fileMissing(), false);
}

UMBRIEL_TEST(replaceRejectionDoesNotDisturbAnImplicitStore) {
  const TempConfigTree tree;
  const std::filesystem::path userHome = tree.path("user");
  const std::filesystem::path systemDir = tree.path("system");
  tree.write("system/umbriel/config.toml", "[layout]\ngap = 17\n");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", userHome.string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", systemDir.string());

  ConfigStore& store = umbriel::configStore();
  store.load(nullptr);
  const uint64_t generation = store.generation();

  std::string errors;
  CHECK(!store.replace(tree.path("missing.toml"), errors).success);
  CHECK(!errors.empty());
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.missingIncludes(), false);
  CHECK_EQ(store.fileMissing(), false);
  CHECK_EQ(store.rootPath(), tree.path("system/umbriel/config.toml"));

  tree.write("user/umbriel/config.toml", "[layout]\ngap = 19\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.rootPath(), userHome / "umbriel/config.toml");
  CHECK_EQ(store.config().layout.gap, 19);
}

UMBRIEL_TEST(titleBarConfigurationUsesTheDocumentedKeys) {
  const TempConfig file;
  file.write(R"(
[appearance.title_bar]
mode = "forced"
height = 42
font = "sans 12"
title_align = "center"
button_position = "left"
button_corner_radius = 4
button_glyph = "never"
button_background = false
[colors.title_bar]
background = "#FF0000FF"
background_unfocused = "#00FF00FF"
text = "#0000FFFF"
text_unfocused = "#FF00FFFF"
close = "#FFFF00FF"
close_glyph = "#FF000080"
close_glyph_hover = "#00FF00FF"
maximize = "#00FFFFFF"
maximize_glyph = "#0000FFFF"
maximize_glyph_hover = "#FF00FFFF"
minimize_glyph = "#FFFF00FF"
minimize_glyph_hover = "#00FFFFFF"
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  const auto& bar = store.config().appearance.titleBar;
  CHECK_EQ(bar.mode, umbriel::TitleBarMode::Forced);
  CHECK_EQ(bar.height, 42);
  CHECK_EQ(bar.font, std::string("sans 12"));
  CHECK_EQ(bar.titleAlign, umbriel::TitleAlign::Center);
  CHECK_EQ(bar.buttonPosition, umbriel::TitleBarButtonSide::Left);
  CHECK_EQ(bar.buttonCornerRadius, 4);
  CHECK_EQ(bar.buttonGlyph, umbriel::TitleBarButtonGlyph::Never);
  CHECK_EQ(bar.buttonBackground, false);
  const auto& colors = store.config().colors.titleBar;
  CHECK_EQ(colors.background[0], 1.0F);
  CHECK_EQ(colors.backgroundUnfocused[1], 1.0F);
  CHECK_EQ(colors.text[2], 1.0F);
  CHECK_EQ(colors.textUnfocused[0], 1.0F);
  CHECK_EQ(colors.close[1], 1.0F);
  CHECK_EQ(colors.maximize[2], 1.0F);
  CHECK_EQ(colors.closeGlyph[0], 1.0F);
  CHECK_EQ(colors.closeGlyph[3], 128.0F / 255.0F);
  CHECK_EQ(colors.closeGlyphHover[1], 1.0F);
  CHECK_EQ(colors.maximizeGlyph[2], 1.0F);
  CHECK_EQ(colors.maximizeGlyphHover[0], 1.0F);
  CHECK_EQ(colors.minimizeGlyph[0], 1.0F);
  CHECK_EQ(colors.minimizeGlyphHover[2], 1.0F);
}

UMBRIEL_TEST(titleBarInvalidValuesAreClaimedAndDiagnosed) {
  const TempConfig file;
  file.write(R"(
[appearance.title_bar]
mode = "always"
height = 500
font = 123
title_align = "middle"
button_position = "middle"
button_corner_radius = 500
button_glyph = "sometimes"
button_background = 1
[colors.title_bar]
close_glyph = true
close_glyph_hover = 1
maximize_glyph = "invalid"
maximize_glyph_hover = false
minimize_glyph = []
minimize_glyph_hover = {}
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.mode, umbriel::TitleBarMode::Off);
  CHECK_EQ(store.config().appearance.titleBar.height, 128);
  CHECK_EQ(store.config().appearance.titleBar.titleAlign, umbriel::TitleAlign::Left);
  CHECK_EQ(store.config().appearance.titleBar.buttonPosition, umbriel::TitleBarButtonSide::Right);
  CHECK_EQ(store.config().appearance.titleBar.buttonCornerRadius, 100);
  CHECK_EQ(store.config().appearance.titleBar.buttonGlyph, umbriel::TitleBarButtonGlyph::Hover);
  CHECK_EQ(store.config().appearance.titleBar.buttonBackground, true);
  CHECK(containsDiagnostic(store, "appearance.title_bar.height = 500 out of range, clamped to 128"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.title_align"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_position"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_corner_radius"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_glyph"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_background"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.mode"));
  for (const auto* key :
       {"close_glyph", "close_glyph_hover", "maximize_glyph", "maximize_glyph_hover", "minimize_glyph",
        "minimize_glyph_hover"}) {
    CHECK(containsDiagnostic(store, std::string("colors.title_bar.") + key));
  }
  CHECK(containsDiagnostic(store, "expected string"));
  CHECK(!containsDiagnostic(store, "unknown key"));
}

UMBRIEL_TEST(titleBarButtonGeometrySettingsHaveValidatedBounds) {
  const TempConfig file;
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[appearance.title_bar]\nheight = 28\nbutton_size = 12\nbutton_gap = 10\nbutton_padding = 15\n");
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  CHECK_EQ(store.config().appearance.titleBar.buttonSize, 12);
  CHECK_EQ(store.config().appearance.titleBar.buttonGap, 10);
  CHECK_EQ(store.config().appearance.titleBar.buttonPadding, 15);

  file.write("[appearance.title_bar]\nheight = 24\nbutton_size = 30\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.buttonSize, 24);
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_size"));

  file.write("[appearance.title_bar]\nbutton_gap = -5\nbutton_padding = -5\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.buttonGap, 0);
  CHECK_EQ(store.config().appearance.titleBar.buttonPadding, -1);
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_gap"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_padding"));

  file.write("[appearance.title_bar]\nbutton_glyph_size = 8\nbutton_glyph_stroke = 1.5\n");
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  CHECK_EQ(store.config().appearance.titleBar.buttonGlyphSize, 8);
  CHECK_EQ(store.config().appearance.titleBar.buttonGlyphStroke, 1.5);

  file.write("[appearance.title_bar]\nbutton_glyph_size = 0\nbutton_glyph_stroke = 0.1\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.buttonGlyphSize, 1);
  CHECK_EQ(store.config().appearance.titleBar.buttonGlyphStroke, 0.5);
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_glyph_size"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_glyph_stroke"));

  file.write("[appearance.title_bar]\nbutton_glyph_size = 200\nbutton_glyph_stroke = 20.0\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.buttonGlyphSize, 128);
  CHECK_EQ(store.config().appearance.titleBar.buttonGlyphStroke, 16.0);
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_glyph_size"));
  CHECK(containsDiagnostic(store, "appearance.title_bar.button_glyph_stroke"));
}

UMBRIEL_TEST(titleBarButtonRadiusHasValidatedBounds) {
  const TempConfig file;
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[appearance.title_bar]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.buttonCornerRadius, -1);
  for (const auto& [value, expected] :
       std::array<std::pair<std::string_view, int>, 4>{{{"-1", -1}, {"0", 0}, {"4", 4}, {"-2", -1}}}) {
    file.write(std::format("[appearance.title_bar]\nbutton_corner_radius = {}\n", value));
    CHECK(store.reload().success);
    CHECK_EQ(store.config().appearance.titleBar.buttonCornerRadius, expected);
    CHECK(!containsDiagnostic(store, "unknown key"));
    if (value == "-2") {
      CHECK(containsDiagnostic(store, "appearance.title_bar.button_corner_radius"));
    } else {
      CHECK(store.diagnostics().empty());
    }
  }
  for (const std::string_view value : {"\"round\"", "0.5"}) {
    file.write(std::format("[appearance.title_bar]\nbutton_corner_radius = {}\n", value));
    CHECK(store.reload().success);
    CHECK_EQ(store.config().appearance.titleBar.buttonCornerRadius, -1);
    CHECK(containsDiagnostic(store, "appearance.title_bar.button_corner_radius"));
    CHECK(!containsDiagnostic(store, "unknown key"));
  }
}

UMBRIEL_TEST(titleBarModesUseStrictVocabulary) {
  const TempConfig file;
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.mode, umbriel::TitleBarMode::Off);
  for (const auto& [name, mode] :
       {std::pair{"forced", umbriel::TitleBarMode::Forced}, std::pair{"on", umbriel::TitleBarMode::On},
        std::pair{"off", umbriel::TitleBarMode::Off}, std::pair{"negotiated", umbriel::TitleBarMode::Negotiated}}) {
    file.write(std::string("[appearance.title_bar]\nmode = \"") + name + "\"\n");
    CHECK(store.reload().success);
    CHECK(store.diagnostics().empty());
    CHECK_EQ(store.config().appearance.titleBar.mode, mode);
  }
  for (const auto* const name : {"auto", "force", "on-demand"}) {
    file.write(std::string("[appearance.title_bar]\nmode = \"") + name + "\"\n");
    CHECK(store.reload().success);
    CHECK_EQ(store.config().appearance.titleBar.mode, umbriel::TitleBarMode::Off);
    CHECK(containsDiagnostic(store, "appearance.title_bar.mode"));
    CHECK(!containsDiagnostic(store, "unknown key"));
  }
  file.write("[appearance.title_bar]\nmode = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.mode, umbriel::TitleBarMode::Off);
  CHECK(containsDiagnostic(store, "appearance.title_bar.mode"));
  CHECK(!containsDiagnostic(store, "unknown key"));
  file.write("[appearance.title_bar]\nenabled = true\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().appearance.titleBar.mode, umbriel::TitleBarMode::Off);
  CHECK(containsDiagnostic(store, "unknown key appearance.title_bar.enabled"));
}

UMBRIEL_TEST(windowRuleLayoutAcceptsNamesAndArraysAndRejectsInvalidSelectors) {
  const TempConfig file;
  file.write(R"(
[[window_rule]]
match.layout = "stacking"
title_bar = "forced"
[[window_rule]]
match.layout = ["scrolling", "dwindle", "master"]
title_bar = "off"
[[window_rule]]
match.layout = []
opacity = 0.5
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  CHECK_EQ(store.config().windowRules.size(), size_t{3});
  CHECK(store.config().windowRules[0].matchLayouts == std::vector{LayoutMode::Stacking});
  CHECK(
      store.config().windowRules[1].matchLayouts
      == (std::vector{LayoutMode::Scrolling, LayoutMode::Dwindle, LayoutMode::Master})
  );
  CHECK(store.config().windowRules[2].matchLayouts.empty());
  file.write(R"(
[[window_rule]]
match.layout = "unknown"
title_bar = "forced"
[[window_rule]]
match.layout = ["stacking", "invalid"]
title_bar = "forced"
[[window_rule]]
match.layout = ["stacking", true]
title_bar = "forced"
[[window_rule]]
match.layout = 1
title_bar = "forced"
[[window_rule]]
match.layout = { mode = "stacking" }
title_bar = "forced"
[[window_rule]]
match.layout = "Stacking"
title_bar = "forced"
)");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules.empty());
  for (int index = 0; index < 6; ++index) {
    CHECK(containsDiagnostic(store, "window_rule[" + std::to_string(index) + "].match.layout"));
  }
  CHECK(!containsDiagnostic(store, "unknown key"));
}

UMBRIEL_TEST(titleBarRuleChoicesAreStrict) {
  const TempConfig file;
  file.write(R"(
[[window_rule]]
title_bar = "forced"
[[window_rule]]
title_bar = "off"
[[window_rule]]
title_bar = "on"
[[window_rule]]
title_bar = "negotiated"
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  CHECK_EQ(store.config().windowRules.size(), size_t{4});
  CHECK_EQ(store.config().windowRules[0].titleBar, umbriel::TitleBarMode::Forced);
  CHECK_EQ(store.config().windowRules[1].titleBar, umbriel::TitleBarMode::Off);
  CHECK_EQ(store.config().windowRules[2].titleBar, umbriel::TitleBarMode::On);
  CHECK_EQ(store.config().windowRules[3].titleBar, umbriel::TitleBarMode::Negotiated);
  file.write(R"(
[[window_rule]]
title_bar = true
[[window_rule]]
title_bar = "always"
[[window_rule]]
title_bar = "auto"
[[window_rule]]
title_bar = "force"
)");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].titleBar.has_value());
  CHECK(!store.config().windowRules[1].titleBar.has_value());
  CHECK(!store.config().windowRules[2].titleBar.has_value());
  CHECK(!store.config().windowRules[3].titleBar.has_value());
  CHECK(containsDiagnostic(store, "window_rule[0].title_bar"));
  CHECK(containsDiagnostic(store, "window_rule[1].title_bar"));
  CHECK(containsDiagnostic(store, "window_rule[2].title_bar"));
  CHECK(containsDiagnostic(store, "window_rule[3].title_bar"));
  CHECK(!containsDiagnostic(store, "unknown key"));
}

UMBRIEL_TEST(titleBarButtonsKeepOrderAndSkipBadEntries) {
  using umbriel::TitleBarButton;
  using Buttons = std::vector<TitleBarButton>;
  const Buttons defaults{TitleBarButton::Minimize, TitleBarButton::Maximize, TitleBarButton::Close};
  const Buttons reordered{TitleBarButton::Close, TitleBarButton::Minimize};
  const Buttons cleaned{TitleBarButton::Maximize, TitleBarButton::Close};
  const TempConfig file;
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("");
  CHECK(store.reload().success);
  CHECK(store.config().appearance.titleBar.buttons == defaults);
  file.write("[appearance.title_bar]\nbuttons = [\"close\", \"minimize\"]\n");
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  CHECK(store.config().appearance.titleBar.buttons == reordered);
  file.write("[appearance.title_bar]\nbuttons = []\n");
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  CHECK(store.config().appearance.titleBar.buttons.empty());
  file.write("[appearance.title_bar]\nbuttons = [\"maximize\", \"shade\", \"maximize\", 3, \"close\"]\n");
  CHECK(store.reload().success);
  CHECK(store.config().appearance.titleBar.buttons == cleaned);
  CHECK(containsDiagnostic(store, "ignoring repeated appearance.title_bar.buttons entry \"maximize\""));
  CHECK(containsDiagnostic(store, "ignoring appearance.title_bar.buttons entry"));
  file.write("[appearance.title_bar]\nbuttons = \"close\"\n");
  CHECK(store.reload().success);
  CHECK(store.config().appearance.titleBar.buttons == defaults);
  CHECK(containsDiagnostic(store, "appearance.title_bar.buttons"));
  CHECK(!containsDiagnostic(store, "unknown key"));
}

UMBRIEL_TEST(titleBarButtonsRuleOverridesOnlyWhenSet) {
  using umbriel::TitleBarButton;
  using Buttons = std::vector<TitleBarButton>;
  const Buttons none;
  const Buttons closeOnly{TitleBarButton::Close};
  const TempConfig file;
  file.write(R"(
[[window_rule]]
match.app_id = "^bare$"
title_bar_buttons = []
[[window_rule]]
match.app_id = "^bare$"
title_bar = "forced"
[[window_rule]]
match.app_id = "^dialog$"
title_bar_buttons = ["close"]
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  const auto resolve = [&](const char* appId) {
    return umbriel::resolveWindowRules(store.config(), {.appId = appId, .title = "title"}, 0);
  };
  // A later rule without the key leaves the earlier override in place.
  CHECK(resolve("bare").titleBarButtons == none);
  CHECK(resolve("dialog").titleBarButtons == closeOnly);
  CHECK(!resolve("other").titleBarButtons.has_value());
}

UMBRIEL_TEST(stackingLayoutLoadsGloballyAndPerWorkspace) {
  const TempConfig file;
  file.write(R"(
[layout]
mode = "stacking"
[[workspace]]
name = "desk"
layout.mode = "stacking"
)");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.config().layout.mode == LayoutMode::Stacking);
  CHECK_EQ(store.config().workspaceRules.size(), size_t{1});
  CHECK(store.config().workspaceRules[0].layout.mode == LayoutMode::Stacking);
}

UMBRIEL_TEST(stackingDropZonesDefaultOnAndRejectNonBooleans) {
  const TempConfig file;
  file.write("[layout.stacking]\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.config().layout.stacking.dropZones);
  CHECK(umbriel::resolveGlobalLayout(store.config()).stacking.dropZones);
  file.write("[layout.stacking]\ndrop_zones = false\n");
  const auto disabled = store.reload();
  CHECK(disabled.success);
  CHECK(disabled.change.layout);
  CHECK(disabled.effects.workspaceLayout);
  CHECK(!store.config().layout.stacking.dropZones);
  CHECK(!umbriel::resolveGlobalLayout(store.config()).stacking.dropZones);
  file.write("[layout.stacking]\ndrop_zones = 1\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.stacking.dropZones);
  CHECK(containsDiagnostic(store, "layout.stacking.drop_zones"));
  CHECK(!containsDiagnostic(store, "unknown key layout.stacking.drop_zones"));
}

UMBRIEL_TEST(stackingDropZonesResolveWorkspaceOverridesAndReloadInheritance) {
  const TempConfig file;
  const auto write = [&file](bool dropZones) {
    file.write(std::string{"[layout.stacking]\ndrop_zones = "} + (dropZones ? "true\n" : "false\n") + R"(
[[workspace]]
name = "inherited"
layout.mode = "stacking"
[[workspace]]
name = "enabled"
layout.stacking.drop_zones = true
[[workspace]]
name = "disabled"
layout.stacking.drop_zones = false
)");
  };
  write(false);
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  const auto resolve = [&store](std::string_view name) {
    return umbriel::resolveWorkspaceLayout(
        store.config(), {.connector = "DP-1", .make = {}, .model = {}, .serial = {}}, name, 0
    );
  };
  CHECK(!resolve("inherited").stacking.dropZones);
  CHECK(resolve("enabled").stacking.dropZones);
  CHECK(!resolve("disabled").stacking.dropZones);
  CHECK(!containsDiagnostic(store, "unknown key"));
  write(true);
  const auto enabled = store.reload();
  CHECK(enabled.success);
  CHECK(enabled.change.layout);
  CHECK(enabled.effects.workspaceLayout);
  CHECK(resolve("inherited").stacking.dropZones);
  CHECK(resolve("enabled").stacking.dropZones);
  CHECK(!resolve("disabled").stacking.dropZones);
}

UMBRIEL_TEST(dropZoneActionsMapToTheirRegion) {
  umbriel::DropZoneActions actions;
  actions.left = DropZoneAction::Maximize;
  actions.right = DropZoneAction::Edges;
  actions.topRight = DropZoneAction::None;
  CHECK(actions.forRegion(umbriel::WindowRegion::Left) == DropZoneAction::Maximize);
  CHECK(actions.forRegion(umbriel::WindowRegion::Right) == DropZoneAction::Edges);
  CHECK(actions.forRegion(umbriel::WindowRegion::TopRight) == DropZoneAction::None);
  // A region nobody set keeps the default.
  CHECK(actions.forRegion(umbriel::WindowRegion::Bottom) == DropZoneAction::Region);
  CHECK(actions.forRegion(umbriel::WindowRegion::BottomLeft) == DropZoneAction::Region);
}

UMBRIEL_TEST(stackingDropZoneActionsDefaultToRegionAndTakeTheFourActions) {
  const TempConfig file;
  file.write("[layout.stacking]\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  // A region nobody named keeps the default action.
  CHECK(!store.config().layout.stacking.dropZoneActions.top);
  const auto allRegion = [](const umbriel::ResolvedLayoutConfig& layout) {
    for (size_t index = 0; index < umbriel::kWindowRegionCount; ++index) {
      if (layout.stacking.dropZoneActions.forRegion(static_cast<umbriel::WindowRegion>(index))
          != DropZoneAction::Region) {
        return false;
      }
    }
    return true;
  };
  CHECK(allRegion(umbriel::resolveGlobalLayout(store.config())));
  file.write("[layout.stacking.drop_zone_actions]\ntop = \"maximize\"\nright = \"edges\"\nbottom_left = \"none\"\n");
  CHECK(store.reload().success);
  const umbriel::ResolvedLayoutConfig resolved = umbriel::resolveGlobalLayout(store.config());
  CHECK(resolved.stacking.dropZoneActions.forRegion(umbriel::WindowRegion::Top) == DropZoneAction::Maximize);
  CHECK(resolved.stacking.dropZoneActions.forRegion(umbriel::WindowRegion::Right) == DropZoneAction::Edges);
  CHECK(resolved.stacking.dropZoneActions.forRegion(umbriel::WindowRegion::BottomLeft) == DropZoneAction::None);
  // The regions nobody named keep the default.
  CHECK(resolved.stacking.dropZoneActions.forRegion(umbriel::WindowRegion::Left) == DropZoneAction::Region);
  CHECK(resolved.stacking.dropZoneActions.forRegion(umbriel::WindowRegion::TopLeft) == DropZoneAction::Region);
  file.write("[layout.stacking.drop_zone_actions]\nleft = \"half\"\n");
  CHECK(store.reload().success);
  CHECK(
      umbriel::resolveGlobalLayout(store.config()).stacking.dropZoneActions.forRegion(umbriel::WindowRegion::Left)
      == DropZoneAction::Region
  );
  // An unknown spelling is reported and leaves the default alone.
  file.write("[layout.stacking.drop_zone_actions]\ntop = \"maximise\"\n");
  CHECK(store.reload().success);
  CHECK(
      umbriel::resolveGlobalLayout(store.config()).stacking.dropZoneActions.forRegion(umbriel::WindowRegion::Top)
      == DropZoneAction::Region
  );
  CHECK(containsDiagnostic(store, "layout.stacking.drop_zone_actions.top"));
  // A region the vocabulary does not have is reported too.
  file.write("[layout.stacking.drop_zone_actions]\nmiddle = \"maximize\"\n");
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "layout.stacking.drop_zone_actions.middle"));
}

UMBRIEL_TEST(stackingDropZoneActionsResolveWorkspaceOverrides) {
  const TempConfig file;
  file.write(R"(
[layout.stacking.drop_zone_actions]
top = "region"
[[workspace]]
name = "inherited"
layout.mode = "stacking"
[[workspace]]
name = "maximizing"
layout.mode = "stacking"
layout.stacking.drop_zone_actions.top = "maximize"
[[workspace]]
name = "edges"
layout.mode = "stacking"
layout.stacking.drop_zone_actions.top = "edges"
[[workspace]]
name = "closed"
layout.mode = "stacking"
layout.stacking.drop_zone_actions.top = "none"
)");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  const auto resolve = [&store](std::string_view name) {
    return umbriel::resolveWorkspaceLayout(
        store.config(), {.connector = "DP-1", .make = {}, .model = {}, .serial = {}}, name, 0
    );
  };
  const auto topOf = [&resolve](std::string_view name) {
    return resolve(name).stacking.dropZoneActions.forRegion(umbriel::WindowRegion::Top);
  };
  CHECK(topOf("inherited") == DropZoneAction::Region);
  CHECK(topOf("maximizing") == DropZoneAction::Maximize);
  CHECK(topOf("edges") == DropZoneAction::Edges);
  CHECK(topOf("closed") == DropZoneAction::None);
  // The regions nobody overrode keep the global value.
  CHECK(
      resolve("maximizing").stacking.dropZoneActions.forRegion(umbriel::WindowRegion::Left) == DropZoneAction::Region
  );
  CHECK(!containsDiagnostic(store, "unknown key"));
}

UMBRIEL_TEST(stackingConfigRejectsRemovedNamesWithoutChangingFloatingWindowVocabulary) {
  const TempConfig file;
  file.write(R"(
[layout]
mode = "floating"
new_exits_fullscreen = "floating"
[layout.stacking]
drop_zones = false
[input]
window_snapping = true
window_drag_toggle = "floating"
[[workspace]]
name = "old-mode"
layout.mode = "floating"
[[window_rule]]
match.is_floating = true
default_floating = true
)");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.config().layout.mode == LayoutMode::Scrolling);
  CHECK(store.config().layout.newExitsFullscreen == umbriel::FullscreenExitScope::Floating);
  CHECK(!store.config().layout.stacking.dropZones);
  CHECK(store.config().input.windowDragToggle == WindowDragToggle::Floating);
  CHECK_EQ(store.config().workspaceRules.size(), size_t{1});
  CHECK(!store.config().workspaceRules[0].layout.mode.has_value());
  CHECK_EQ(store.config().windowRules.size(), size_t{1});
  CHECK(store.config().windowRules[0].matchFloating == true);
  CHECK(store.config().windowRules[0].defaultFloating == true);
  CHECK(containsDiagnostic(store, "layout.mode"));
  CHECK(containsDiagnostic(store, "unknown key input.window_snapping"));
  CHECK(!containsDiagnostic(store, "unknown key layout.stacking"));
}

UMBRIEL_TEST(wideScrollingExtentsLoadUpToTheWideCeiling) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);

  // Presets above 1.0 load unclamped: scrolling columns may span several viewports.
  file.write("[layout]\nextent_presets = [0.5, 2.0]\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().layout.extentPresets.size(), size_t{2});
  CHECK(store.config().layout.extentPresets[1] == 2.0);

  // Beyond the wide ceiling clamps with the usual diagnostic.
  file.write("[layout]\nextent_presets = [0.5, 9.0]\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.extentPresets[1] == 4.0);
  CHECK(containsDiagnostic(store, "layout.extent_presets"));

  file.write("[layout.scrolling]\ndefault_extent_fraction = 2.0\n");
  CHECK(store.reload().success);
  CHECK(store.config().layout.scrolling.defaultExtentFraction.value_or(0.0) == 2.0);

  file.write("[output.DP-1.layout.scrolling]\ndefault_extent_fraction = 1.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().outputs[0].layout.scrolling.defaultExtentFraction.value_or(0.0) == 1.5);

  file.write("[[window_rule]]\nmatch.app_id = \"^wide$\"\ndefault_scrolling_extent = 1.5\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules[0].defaultScrollingExtent.value_or(0.0) == 1.5);
}

UMBRIEL_TEST(dimBehindRulesMergeAndValidate) {
  const TempConfig file;
  file.write(R"(
[[window_rule]]
match.app_id = "^launcher$"
dim_behind = 0.5
[[window_rule]]
match.app_id = "^launcher$"
blur = true
[[window_rule]]
match.app_id = "^launcher$"
match.is_focused = false
dim_behind = 0.0
[[layer_rule]]
match.namespace = "^launcher$"
dim_behind = 0.6
[[layer_rule]]
match.namespace = "^launcher$"
blur = true
[[layer_rule]]
match.namespace = "^launcher$"
match.layer = "bottom"
dim_behind = 0.0
)");
  auto& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  umbriel::WindowRuleState state;
  state.focused = true;
  const auto window = [&](const char* appId) {
    return umbriel::resolveWindowRules(store.config(), {.appId = appId, .title = "title", .state = state}, 0);
  };
  CHECK(window("launcher").dimBehind == 0.5);
  CHECK(!window("other").dimBehind.has_value());
  state.focused = false;
  CHECK(window("launcher").dimBehind == 0.0);
  using Layer = umbriel::LayerShellLayer;
  CHECK(umbriel::resolveLayerRules(store.config(), "launcher", Layer::Overlay, 0).dimBehind == 0.6);
  CHECK(umbriel::resolveLayerRules(store.config(), "launcher", Layer::Bottom, 0).dimBehind == 0.0);
  CHECK(!umbriel::resolveLayerRules(store.config(), "other", Layer::Overlay, 0).dimBehind.has_value());
  auto changedWindow = store.config().windowRules[0];
  changedWindow.dimBehind = 0.25;
  CHECK(changedWindow != store.config().windowRules[0]);
  auto changedLayer = store.config().layerRules[0];
  changedLayer.dimBehind = 0.25;
  CHECK(changedLayer != store.config().layerRules[0]);
  file.write("[[window_rule]]\ndim_behind = 2.0\n[[layer_rule]]\ndim_behind = -1.0\n");
  CHECK(store.reload().success);
  CHECK(store.config().windowRules[0].dimBehind == 1.0);
  CHECK(store.config().layerRules[0].dimBehind == 0.0);
  CHECK(containsDiagnostic(store, "dim_behind"));
  file.write("[[window_rule]]\ndim_behind = true\n[[layer_rule]]\ndim_behind = \"dark\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().windowRules[0].dimBehind.has_value());
  CHECK(!store.config().layerRules[0].dimBehind.has_value());
  CHECK(containsDiagnostic(store, "dim_behind"));
}

namespace {
  // The override table `umbriel config set <key> <value>` would add.
  toml::table overrideOf(std::string_view key, std::string_view value) {
    std::string error;
    const auto segments = umbriel::configoverrides::parseKey(key, error);
    CHECK(segments.has_value());
    auto table = umbriel::configoverrides::assignment(*segments, value, error);
    CHECK(table.has_value());
    return table.value_or(toml::table{});
  }
} // namespace

UMBRIEL_TEST(runtimeOverrideOutlivesReloadAndUnsetRestoresFile) {
  const TempConfig file;
  file.write("[layout]\ngap = 10\n");
  const std::string path = file.path().string();
  ConfigStore& store = umbriel::configStore();
  store.load(path.c_str());
  CHECK_EQ(store.config().layout.gap, 10);

  std::string errors;
  const umbriel::ConfigReloadResult set = store.applyOverrides(overrideOf("layout.gap", "20"), true, errors);
  CHECK(set.success);
  CHECK(set.change.layout);
  CHECK(!set.change.input);
  CHECK_EQ(store.config().layout.gap, 20);

  file.write("[layout]\ngap = 12\n");
  CHECK(store.reload().success);
  CHECK_EQ(store.config().layout.gap, 20);

  const umbriel::ConfigReloadResult unset = store.applyOverrides({}, false, errors);
  CHECK(unset.success);
  CHECK_EQ(store.config().layout.gap, 12);
  CHECK(store.overrides().empty());

  CHECK(store.applyOverrides(overrideOf("layout.gap", "30"), true, errors).success);
  store.load(path.c_str());
  CHECK(store.overrides().empty());
  CHECK_EQ(store.config().layout.gap, 12);
}

UMBRIEL_TEST(rejectedOverrideLeavesStoreUntouched) {
  const TempConfig file;
  file.write("[layout]\ngap = 10\ngapp = 1\n");
  const std::string path = file.path().string();
  ConfigStore& store = umbriel::configStore();
  store.load(path.c_str());
  const umbriel::Config before = store.config();
  const uint64_t generation = store.generation();
  const size_t fileWarnings = store.diagnostics().size();
  CHECK_EQ(fileWarnings, size_t{1});

  std::string errors;
  CHECK(!store.applyOverrides(overrideOf("input.touchpad.enabled", "\"yes\""), true, errors).success);
  CHECK(errors.contains("input.touchpad.enabled"));
  errors.clear();
  CHECK(!store.applyOverrides(overrideOf("layout.gaps", "1"), true, errors).success);
  CHECK(errors.contains("unknown key layout.gaps"));
  CHECK(!errors.contains("layout.gapp"));
  CHECK(store.overrides().empty());
  CHECK(store.config() == before);
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.diagnostics().size(), fileWarnings);

  // The file's own warning does not refuse an unrelated override.
  errors.clear();
  CHECK(store.applyOverrides(overrideOf("input.touchpad.enabled", "false"), true, errors).success);
  CHECK(!store.config().input.touchpad.enabled);
  CHECK(store.applyOverrides({}, false, errors).success);
}

UMBRIEL_TEST(keybindOverridesRejectDifferentInvalidArguments) {
  const TempConfigTree tree;
  tree.write("config.toml", "[keybinds]\n\"Mod+1\" = \"workspace-switch 1 --output DP-1\"\n");
  const auto overridesPath = tree.path("overrides.toml");
  ConfigStore& store = umbriel::configStore();
  store.load(tree.path("config.toml").c_str(), overridesPath.c_str());
  CHECK(containsDiagnostic(store, "workspace-switch 1 --output DP-1"));

  const auto invalid = overrideOf(R"(keybinds."Mod+1")", R"("workspace-switch --index -7")");
  std::string errors;
  CHECK(!store.applyOverrides(invalid, true, errors).success);
  CHECK(errors.contains("workspace-switch --index -7"));
  CHECK(store.overrides().empty());
  CHECK(!store.commitPersistedOverrides(invalid, true, errors).success);
  CHECK(!std::filesystem::exists(overridesPath));
}

UMBRIEL_TEST(overrideAppliesWithoutConfigFile) {
  const TempConfigTree tree;
  tree.write("system/.keep", "");
  const ScopedEnvironment configHome("XDG_CONFIG_HOME", tree.path("user").string());
  const ScopedEnvironment configDirs("XDG_CONFIG_DIRS", tree.path("system").string());
  ConfigStore& store = umbriel::configStore();
  store.load(nullptr, nullptr, tree.path("data").c_str());
  CHECK(store.fileMissing());
  const size_t defaultBinds = store.config().keybinds.size();
  CHECK(defaultBinds > 0);

  std::string errors;
  CHECK(store.applyOverrides(overrideOf("layout.gap", "33"), true, errors).success);
  CHECK_EQ(store.config().layout.gap, 33);
  CHECK(store.fileMissing());
  CHECK_EQ(store.config().keybinds.size(), defaultBinds);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().layout.gap, 33);
  CHECK(store.applyOverrides({}, false, errors).success);
}

UMBRIEL_TEST(overrideKeysAndValuesParse) {
  namespace overrides = umbriel::configoverrides;
  std::string error;
  const auto quoted = overrides::parseKey(R"(output."HDMI-A-1".scale)", error);
  CHECK(quoted.has_value());
  CHECK(*quoted == (std::vector<std::string>{"output", "HDMI-A-1", "scale"}));
  const auto dotted = overrides::parseKey("effects.preset.'a.b' . shader", error);
  CHECK(dotted.has_value());
  CHECK(*dotted == (std::vector<std::string>{"effects", "preset", "a.b", "shader"}));
  CHECK(!overrides::parseKey("a = 1\nb", error).has_value());
  CHECK(error.contains("invalid config key"));
  CHECK(!overrides::parseKey("layout..gap", error).has_value());
  CHECK(!overrides::parseKey("", error).has_value());
  CHECK(!overrides::parseKey("\"open", error).has_value());

  const std::vector<std::string> key{"input", "touchpad", "enabled"};
  CHECK(!overrides::assignment(key, "false\nx = 1", error).has_value());
  CHECK(!overrides::assignment(key, "yes", error).has_value());
  CHECK(error.contains("invalid TOML value"));

  toml::table table = overrideOf("input.touchpad.enabled", "false");
  overrides::overlay(table, overrideOf("input.touchpad.tap", "true"));
  overrides::overlay(table, overrideOf("layout.gap", "4"));
  CHECK(overrides::contains(table, key));
  CHECK(overrides::remove(table, key));
  CHECK(!overrides::remove(table, key));
  CHECK(table.contains("input"));
  CHECK(overrides::remove(table, std::vector<std::string>{"input", "touchpad", "tap"}));
  CHECK(!table.contains("input"));
  CHECK(table.contains("layout"));
}

UMBRIEL_TEST(activeDocumentReportsDefaultsAndOverrides) {
  namespace overrides = umbriel::configoverrides;
  const TempConfig file;
  file.write("[output.DP-1]\nscale = 1.5\n");
  const std::string path = file.path().string();
  ConfigStore& store = umbriel::configStore();
  store.load(path.c_str());

  const std::vector<std::string> enabled{"input", "touchpad", "enabled"};
  const std::vector<std::string> scale{"output", "DP-1", "scale"};
  const auto document = [&] { return overrides::activeDocument(store.effective(), store.config()); };
  const nlohmann::json initial = document();
  CHECK(overrides::find(initial, enabled) != nullptr);
  CHECK(*overrides::find(initial, enabled) == true);
  CHECK(overrides::find(initial, scale) != nullptr);
  CHECK(*overrides::find(initial, scale) == 1.5);
  CHECK(overrides::find(initial, std::vector<std::string>{"input", "touchpad", "nope"}) == nullptr);

  std::string errors;
  CHECK(store.applyOverrides(overrideOf("input.touchpad.enabled", "false"), true, errors).success);
  CHECK(*overrides::find(document(), enabled) == false);
  CHECK(overrides::contains(store.overrides(), enabled));
  CHECK(store.applyOverrides({}, false, errors).success);
}

UMBRIEL_TEST(configDocumentsReportOneFormForEverySpelling) {
  namespace overrides = umbriel::configoverrides;
  const TempConfig file;
  const std::string path = file.path().string();
  ConfigStore& store = umbriel::configStore();
  const std::vector<std::string> key{"layout", "new_exits_fullscreen"};
  const nlohmann::json all{"tiled", "floating", "pinned"};
  for (const auto& [written, reported] : std::initializer_list<std::pair<std::string_view, nlohmann::json>>{
           {R"("all")", all},
           {R"(["all"])", all},
           {R"(["pinned", "tiled", "floating"])", all},
           {R"("floating")", nlohmann::json{"floating"}},
           {R"(["floating", "tiled"])", nlohmann::json{"tiled", "floating"}},
           {"[]", nlohmann::json::array()},
       }) {
    file.write(std::format("[layout]\nnew_exits_fullscreen = {}\n", written));
    store.load(path.c_str());
    // The base layer reports the handwritten value in the same form as the active one.
    for (const auto& document :
         {overrides::activeDocument(store.base(), store.baseConfig()),
          overrides::activeDocument(store.effective(), store.config())}) {
      const auto* value = overrides::find(document, key);
      CHECK(value != nullptr && *value == reported);
    }
  }
}

UMBRIEL_TEST(globalShortcutOverridesMergeByApplicationAndShortcutWithoutChangingChordText) {
  const TempConfig file;
  file.writeInclude(R"(
[global_shortcuts."org.test.App"]
talk = "Ctrl+M"
keep = "F18"
[global_shortcuts."org.test.Other"]
talk = "Ctrl+K"
)");
  file.write("[include]\nfiles = [\"" + file.includeName() + "\"]\n" + R"(
[global_shortcuts."org.test.App"]
talk = "Mod+Shift+M"
disabled = ""
plain = "a"
shifted = "Shift+A"
"action.with.dots" = "XF86AudioMute"
)");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK(store.diagnostics().empty());
  const auto& entries = store.config().globalShortcuts;
  CHECK_EQ(entries.size(), size_t{2});
  CHECK_EQ(entries.at("org.test.App").at("talk"), "Mod+Shift+M");
  CHECK_EQ(entries.at("org.test.App").at("keep"), "F18");
  CHECK_EQ(entries.at("org.test.App").at("disabled"), "");
  CHECK_EQ(entries.at("org.test.App").at("plain"), "a");
  CHECK_EQ(entries.at("org.test.App").at("shifted"), "Shift+A");
  CHECK_EQ(entries.at("org.test.App").at("action.with.dots"), "XF86AudioMute");
  CHECK_EQ(entries.at("org.test.Other").at("talk"), "Ctrl+K");
}

UMBRIEL_TEST(invalidGlobalShortcutOverridesRejectReloadWithoutLosingTheActiveConfig) {
  std::vector<std::string> invalid{
      "global_shortcuts = 1\n",
      "global_shortcuts = []\n",
      "[[global_shortcuts]]\napp = {}\n",
      "[global_shortcuts]\napp = \"F16\"\n",
      "[global_shortcuts]\napp = []\n",
      "[global_shortcuts.\"\"]\ntalk = \"F16\"\n",
      "[global_shortcuts.app]\n\"\" = \"F16\"\n",
      "[global_shortcuts.\"" + std::string(257, 'a') + "\"]\ntalk = \"F16\"\n",
      "[global_shortcuts.app]\n\"" + std::string(257, 'a') + "\" = \"F16\"\n",
  };
  for (const std::string_view value : {"1", "true", "[]", "{}", "[\"F16\"]", "{ chord = \"F16\" }"}) {
    invalid.push_back("[global_shortcuts.app]\ntalk = " + std::string(value) + "\n");
  }
  for (const std::string_view chord :
       {"Mod", "Ctrl+MouseLeft", "Mod+WheelUp", "submap[test],Mod+h", "unknown_key", "Caps+F16", "Ctrl+\\u0000"}) {
    invalid.push_back("[global_shortcuts.app]\ntalk = \"" + std::string(chord) + "\"\n");
  }
  invalid.push_back("[global_shortcuts.app]\ntalk = \"" + std::string(257, 'a') + "\"\n");
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[global_shortcuts.\"org.test.App\"]\ntalk = \"Ctrl+M\"\n");
  CHECK(store.reload().success);
  const auto active = store.config();
  const auto generation = store.generation();
  for (const auto& document : invalid) {
    file.write(document + "[layout]\ngap = 99\n");
    CHECK(!store.reload().success);
    CHECK_EQ(store.generation(), generation);
    CHECK(store.config() == active);
    CHECK(std::ranges::any_of(store.diagnostics(), [&](const ConfigDiagnostic& diagnostic) {
      return diagnostic.severity == ConfigDiagnostic::Severity::Error
          && diagnostic.message.contains("global_shortcuts")
          && diagnostic.file == file.path().string()
          && diagnostic.line > 0;
    }));
  }
}

UMBRIEL_TEST(globalShortcutOnlyReloadTracksChangesAndRemoval) {
  const TempConfig file;
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  file.write("[global_shortcuts.\"org.test.App\"]\ntalk = \"F16\"\n");
  CHECK(store.reload().success);
  file.write("[global_shortcuts.\"org.test.App\"]\ntalk = \"\"\n");
  const auto disabled = store.reload();
  CHECK(disabled.success);
  CHECK(disabled.change.globalShortcuts);
  CHECK(!disabled.change.keybinds);
  CHECK(!disabled.effects.any());
  CHECK_EQ(store.config().globalShortcuts.at("org.test.App").at("talk"), "");
  file.write("");
  const auto removed = store.reload();
  CHECK(removed.success);
  CHECK(removed.change.globalShortcuts);
  CHECK(store.config().globalShortcuts.empty());
}

UMBRIEL_TEST(globalShortcutRuntimeOverridesUseTheDeclaredSchemaAndValidation) {
  const TempConfig file;
  file.write("[global_shortcuts.\"org.test.App\"]\n\"action.with.dots\" = \"F16\"\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  const std::string key = R"(global_shortcuts."org.test.App"."action.with.dots")";
  std::string errors;
  CHECK(store.applyOverrides(overrideOf(key, "\"\""), true, errors).success);
  CHECK_EQ(store.config().globalShortcuts.at("org.test.App").at("action.with.dots"), "");
  CHECK(!store.applyOverrides(overrideOf(key, "\"Mod+MouseLeft\""), true, errors).success);
  CHECK_EQ(store.config().globalShortcuts.at("org.test.App").at("action.with.dots"), "");
  CHECK(store.applyOverrides({}, false, errors).success);
  CHECK_EQ(store.config().globalShortcuts.at("org.test.App").at("action.with.dots"), "F16");
}

UMBRIEL_TEST(outputPositionClampingReportsWarning) {
  const TempConfig file;
  file.write("[output.\"DP-1\"]\nposition = [250000, -500]\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  CHECK_EQ(store.config().outputs.size(), 1U);
  CHECK(store.config().outputs[0].position.has_value());
  CHECK_EQ((*store.config().outputs[0].position)[0], 100000);
  CHECK_EQ((*store.config().outputs[0].position)[1], -500);
  CHECK(containsDiagnostic(store, "out of range, clamped to 100000"));
}

UMBRIEL_TEST(deepIncludeChainStopsAtDepthLimit) {
  const auto dir = std::filesystem::temp_directory_path() / ("umbriel-include-depth-" + std::to_string(getpid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  constexpr int kFiles = 35;
  for (int i = 0; i < kFiles; ++i) {
    std::ofstream out(dir / ("level_" + std::to_string(i) + ".toml"));
    if (i + 1 < kFiles) {
      out << "[include]\nfiles = [\"level_" << (i + 1) << ".toml\"]\n";
    } else {
      out << "[layout]\ngap = 12\n";
    }
  }
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(dir / "level_0.toml", true);
  const auto reloaded = store.reload();
  CHECK(!reloaded.success);
  CHECK(containsDiagnostic(store, "include depth limit"));
  std::filesystem::remove_all(dir);
}

UMBRIEL_TEST(persistedOverridesLayerWatchAndAtomicCommit) {
  namespace overrides = umbriel::configoverrides;
  const TempConfig file;
  const auto overridesPath =
      std::filesystem::temp_directory_path() / ("umbriel-persisted-overrides-" + std::to_string(getpid()) + ".toml");
  std::filesystem::remove(overridesPath);
  file.write("[layout]\ngap = 10\n");

  ConfigStore& store = umbriel::configStore();
  // Without --overrides, persistent commit is refused.
  store.load(file.path().c_str());
  std::string errors;
  CHECK(!store.commitPersistedOverrides(overrideOf("layout.gap", "20"), true, errors).success);
  CHECK(!std::filesystem::exists(overridesPath));

  // Missing overrides file is valid at startup and added to watch paths.
  store.load(file.path().c_str(), overridesPath.c_str());
  CHECK_EQ(store.config().layout.gap, 10);
  CHECK(store.persistedOverrides().empty());
  CHECK(std::ranges::find(store.watchPaths(), overridesPath) != store.watchPaths().end());

  // Valid commit persists atomically, updates effective, and preserves base.
  CHECK(store.commitPersistedOverrides(overrideOf("layout.gap", "24"), true, errors).success);
  CHECK_EQ(store.config().layout.gap, 24);
  CHECK(std::filesystem::exists(overridesPath));
  const auto baseDoc = overrides::activeDocument(store.base(), store.baseConfig());
  const auto activeDoc = overrides::activeDocument(store.effective(), store.config());
  CHECK_EQ(baseDoc["layout"]["gap"], 10);
  CHECK_EQ(activeDoc["layout"]["gap"], 24);

  // Invalid commit is rejected without touching active config or disk.
  CHECK(!store.commitPersistedOverrides(overrideOf("layout.gaps", "99"), true, errors).success);
  CHECK_EQ(store.config().layout.gap, 24);

  // Ephemeral runtime overrides sit above persisted overrides and cannot mask an invalid persisted value.
  CHECK(store.applyOverrides(overrideOf("layout.gap", "36"), true, errors).success);
  CHECK_EQ(store.config().layout.gap, 36);
  CHECK(!store.commitPersistedOverrides(overrideOf("layout.gap", "\"bad\""), true, errors).success);
  CHECK_EQ(store.config().layout.gap, 36);
  CHECK(store.applyOverrides({}, false, errors).success);
  CHECK_EQ(store.config().layout.gap, 24);

  // Reload picks up persisted overrides from disk.
  CHECK(store.reload().success);
  CHECK_EQ(store.config().layout.gap, 24);

  // Empty persisted commit removes the overrides file and restores base.
  CHECK(store.commitPersistedOverrides({}, false, errors).success);
  CHECK_EQ(store.config().layout.gap, 10);
  CHECK(!std::filesystem::exists(overridesPath));
}

UMBRIEL_TEST(previewValidatesWithoutPublishingOutputChanges) {
  const TempConfig file;
  const auto saved = file.path().parent_path() / file.includeName();
  file.write("[output.DP-1]\nscale = 1.25\n");
  auto& store = umbriel::configStore();
  std::string errors;
  umbriel::Config candidate;
  const auto edit = overrideOf("output.DP-1.scale", "2.0");
  store.load(file.path().c_str());
  CHECK(!store.previewOutputs(edit, candidate, errors));
  store.load(file.path().c_str(), saved.c_str());
  const auto generation = store.generation();
  const auto watchPaths = store.watchPaths();
  CHECK(store.previewOutputs(edit, candidate, errors));
  CHECK_EQ(candidate.outputs.at(0).scale, std::optional(2.0));
  CHECK(!store.previewOutputs(overrideOf("output.DP-1.scale", "\"bad\""), candidate, errors));
  CHECK_EQ(store.generation(), generation);
  CHECK_EQ(store.watchPaths(), watchPaths);
  CHECK_EQ(store.config().outputs.at(0).scale, std::optional(1.25));
  CHECK(store.diagnostics().empty());
  CHECK(store.persistedOverrides().empty());
  CHECK(!std::filesystem::exists(saved));
  file.write("[output.DP-1]\nscale = 1.5\n");
  CHECK(!store.confirmOutputs(edit, errors).success);
  CHECK(!std::filesystem::exists(saved));
  CHECK_EQ(store.generation(), generation);
}

UMBRIEL_TEST(keybindAliasesRespectIncludeOrder) {
  const TempConfig file;
  file.writeInclude("[keybinds]\n'Shift+Ctrl+Return' = 'close'\n'Shift+Ctrl+Space' = 'unbind'\n");
  file.write(
      "[include]\nfiles = ['"
      + file.includeName()
      + "']\n[keybinds]\n'Ctrl+Shift+Return' = 'unbind'\n'Ctrl+Shift+Space' = 'spawn restored'\n"
  );
  auto& store = umbriel::configStore();
  store.load(file.path().c_str());
  CHECK_EQ(store.config().keybinds.size(), 1U);
  CHECK(std::ranges::any_of(store.config().keybinds, [](const auto& bind) { return bind.keysym == XKB_KEY_space; }));
}

UMBRIEL_TEST(keybindUnbindTombstoneRemovesBothPhasesAndIsolatesSubmaps) {
  const TempConfig file;
  const auto overridesPath =
      std::filesystem::temp_directory_path() / ("umbriel-unbind-overrides-" + std::to_string(getpid()) + ".toml");
  std::filesystem::remove(overridesPath);
  file.write(
      "[general]\nmod_key = \"Super\"\n"
      "[keybinds]\n"
      "\"Mod+Space\" = { action = \"spawn launcher\", release = \"spawn released\" }\n"
      "\"submap[resize],Mod+Space\" = \"spawn resize-launcher\"\n"
      "\"Super+Return\" = \"spawn base-term\"\n"
  );

  ConfigStore& store = umbriel::configStore();
  store.load(file.path().c_str(), overridesPath.c_str());
  const auto countSpaceIn = [&](std::string_view submap) {
    return std::ranges::count_if(store.config().keybinds, [&](const umbriel::Keybind& kb) {
      return kb.submap == submap && kb.keysym == XKB_KEY_space;
    });
  };
  CHECK_EQ(countSpaceIn(""), 2);
  CHECK_EQ(countSpaceIn("resize"), 1);

  // Exercise both directions of the symbolic modifier alias.
  toml::table next;
  toml::table keybinds;
  keybinds.insert("Super+Space", "unbind");
  keybinds.insert("Mod+Return", "spawn override-term");
  next.insert("keybinds", std::move(keybinds));
  std::string errors;
  CHECK(store.commitPersistedOverrides(std::move(next), true, errors).success);
  CHECK(store.diagnostics().empty());
  // Both press and release phases in default submap are gone; resize submap is untouched.
  CHECK_EQ(countSpaceIn(""), 0);
  CHECK_EQ(countSpaceIn("resize"), 1);
  // Override won over base's "Super+Return" regardless of alphabetical key order.
  const auto retBind = std::ranges::find_if(store.config().keybinds, [](const umbriel::Keybind& kb) {
    return kb.submap.empty() && kb.keysym == XKB_KEY_Return;
  });
  CHECK(retBind != store.config().keybinds.end());
  CHECK_EQ(std::get<umbriel::SpawnArg>(retBind->payload).command, "override-term");

  CHECK(store.commitPersistedOverrides({}, false, errors).success);
  CHECK_EQ(countSpaceIn(""), 2);
  std::filesystem::remove(overridesPath);
}

UMBRIEL_TEST(jsonAssignmentConvertsTypesAndRejectsNull) {
  namespace overrides = umbriel::configoverrides;
  std::string error;
  const auto key = overrides::parseKey("layout.gap", error);
  CHECK(key.has_value());
  const auto intAssign = overrides::jsonAssignment(*key, nlohmann::json(16), error);
  CHECK(intAssign.has_value());
  CHECK_EQ((*intAssign)["layout"]["gap"].value<int64_t>(), 16);

  CHECK(!overrides::jsonAssignment(*key, nlohmann::json(nullptr), error).has_value());
  const uint64_t tooLarge = static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1;
  CHECK(!overrides::jsonAssignment(*key, nlohmann::json(tooLarge), error).has_value());
  CHECK(!overrides::jsonAssignment(*key, nlohmann::json::array({tooLarge}), error).has_value());

  const auto rulesKey = overrides::parseKey("window_rule", error);
  CHECK(rulesKey.has_value());
  const nlohmann::json rules =
      nlohmann::json::array({{{"match", {{"app_id", "firefox"}}}, {"default_floating", true}}});
  const auto rulesAssign = overrides::jsonAssignment(*rulesKey, rules, error);
  CHECK(rulesAssign.has_value());
  const auto rulesJson = overrides::toJson(*rulesAssign);
  CHECK_EQ(rulesJson["window_rule"], rules);
}

UMBRIEL_TEST(persistedOverridesRejectRootIncludeAndSymlinkAliases) {
  const TempConfig file;
  const std::string includeBytes = "[layout]\ngap = 12\n";
  const std::string baseBytes = std::format("[include]\nfiles = [\"{}\"]\n", file.includeName());
  file.writeInclude(includeBytes);
  file.write(baseBytes);

  const auto symlinkAlias =
      std::filesystem::temp_directory_path() / ("umbriel-base-symlink-" + std::to_string(getpid()) + ".toml");
  std::filesystem::remove(symlinkAlias);
  std::filesystem::create_symlink(file.path(), symlinkAlias);

  const auto readAll = [](const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };

  ConfigStore& store = umbriel::configStore();
  std::string errors;
  const std::filesystem::path includePath = file.path().parent_path() / file.includeName();
  for (const auto& alias : {file.path(), symlinkAlias, includePath}) {
    store.load(file.path().c_str(), alias.c_str());
    CHECK(!store.commitPersistedOverrides(overrideOf("layout.gap", "24"), true, errors).success);
    CHECK(!store.commitPersistedOverrides({}, false, errors).success);
    CHECK_EQ(readAll(file.path()), baseBytes);
    CHECK_EQ(readAll(includePath), includeBytes);
  }

  std::filesystem::remove(symlinkAlias);
}

UMBRIEL_TEST(backdropInputIsOptInAndParticipatesInReloadEquality) {
  const TempConfigTree tree;
  tree.write("glass.glsl", "vec4 backdrop(vec2 uv) { return umbriel_sample_blurred(uv); }");
  const std::string base = "[effects.preset.glass]\nkind = 'backdrop'\nshader = 'glass.glsl'\n";
  tree.write("config.toml", base);
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto before = store.config().effects;
  CHECK_EQ(before.presets[0].backdropInput.blurRadius, 0);
  CHECK(!before.presets[0].backdropInput.includeTitleBar);
  tree.write(
      "config.toml",
      base
          + "[effects.preset.glass.backdrop_input]\nblur_radius = 5\nblur_passes = 3\npadding = 16\ninclude_title_bar "
            "= true\n"
  );
  CHECK(store.reload().success);
  const auto& after = store.config().effects;
  CHECK(before != after);
  CHECK_EQ(after.presets[0].backdropInput.blurRadius, 5);
  CHECK_EQ(after.presets[0].backdropInput.blurPasses, 3);
  CHECK_EQ(after.presets[0].backdropInput.padding, 16);
  CHECK(after.presets[0].backdropInput.includeTitleBar);
  tree.write(
      "config.toml", base + "[effects.preset.glass.backdrop_input]\nblur_radius = 999\nblur_passes = 0\npadding = -1\n"
  );
  CHECK(store.reload().success);
  CHECK(containsDiagnostic(store, "blur_radius"));
  CHECK(containsDiagnostic(store, "blur_passes"));
  CHECK(containsDiagnostic(store, "padding"));
}

UMBRIEL_TEST(nativeCombinedBlurIsOptInAndReloadable) {
  const TempConfigTree tree;
  tree.write("config.toml", "[appearance.blur]\noptimized = false\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto before = store.config().appearance.blur;
  CHECK(!before.includeTitleBar);
  tree.write("config.toml", "[appearance.blur]\noptimized = false\ninclude_title_bar = true\n");
  CHECK(store.reload().success);
  CHECK(store.config().appearance.blur.includeTitleBar);
  CHECK(before != store.config().appearance.blur);
  tree.write("config.toml", "[appearance.blur]\ninclude_title_bar = false\n");
  CHECK(store.reload().success);
  CHECK(!store.config().appearance.blur.includeTitleBar);
}

UMBRIEL_TEST(materialPassesLoadReloadAndRejectAmbiguity) {
  const TempConfigTree tree;
  tree.write("head.glsl", "vec4 window(vec2 uv) { return umbriel_sample(uv); }");
  tree.write("tail.glsl", "vec4 window(vec2 uv) { return vec4(1); }");
  const std::string base = "[effects.preset.material]\nkind = 'window'\n";
  const std::string chain = "passes = [{shader='head.glsl'}, {shader='tail.glsl'}]\n";
  tree.write("config.toml", base + chain);
  auto& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  const auto before = store.config().effects;
  CHECK_EQ(before.presets[0].passes.size(), 1U);
  CHECK(!before.presets[0].inert());
  tree.write("tail.glsl", "vec4 window(vec2 uv) { return vec4(0); }");
  CHECK(store.reload().success);
  CHECK(before != store.config().effects);
  tree.write("config.toml", base + "shader = 'head.glsl'\n" + chain);
  CHECK(store.reload().success);
  CHECK(store.config().effects.presets[0].inert());
  CHECK(containsDiagnostic(store, "cannot be combined"));
  tree.write("config.toml", base + "passes = [{shader='head.glsl'}, {shader='missing.glsl'}]\n");
  CHECK(store.reload().success);
  CHECK(store.config().effects.presets[0].inert());
  tree.write("config.toml", base + "passes = []\n");
  CHECK(store.reload().success);
  CHECK(store.config().effects.presets[0].inert());
  CHECK(containsDiagnostic(store, "1-8"));
  std::string entries;
  for (int i = 0; i < 9; ++i) {
    entries += "{shader='head.glsl'},";
    tree.write("config.toml", std::format("{}passes = [{}]\n", base, entries));
    CHECK(store.reload().success);
    CHECK_EQ(store.config().effects.presets[0].inert(), i == 8);
  }
  tree.write("config.toml", base + "passes = [{shader='head.glsl'}, {}]\n");
  CHECK(store.reload().success);
  CHECK(store.config().effects.presets[0].inert());
  CHECK(containsDiagnostic(store, "requires shader"));
}

UMBRIEL_TEST(layerBackdropsValidateAndRefreshTheMappedMaterial) {
  const TempConfigTree tree;
  tree.write("lens.glsl", "vec4 backdrop(vec2 uv) { return umbriel_sample_blurred(uv); }");
  const std::string base = R"(
[effects.preset.lens]
kind = "backdrop"
shader = "lens.glsl"
[effects.preset.lens.glass]
refraction = -70
bezel = 44
dispersion = 0.08
highlight = 0.8
outline = 0.25
tint = "#FF000080"
)";
  const std::string rules = R"(
[[layer_rule]]
backdrop_effect = "lens"
corner_radius = 8
[[layer_rule]]
match.namespace = "panel"
backdrop_effect = "off"
[[layer_rule]]
backdrop_effect = "missing"
[effects.pool.lenses]
kind = "backdrop"
choose = ["lens"]
[[layer_rule]]
backdrop_effect = "lenses"
)";
  tree.write("config.toml", base);
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(tree.path("config.toml"), true);
  CHECK(store.reload().success);
  tree.write("config.toml", base + rules);
  const auto added = store.reload();
  CHECK(added.success && added.effects.effects && added.effects.layerEffects);
  const auto& cfg = store.config();
  CHECK(containsDiagnostic(store, "missing"));
  CHECK(!cfg.layerRules.at(2).backdropEffect);
  CHECK(!cfg.layerRules.at(3).backdropEffect);
  CHECK(containsDiagnostic(store, "a preset is required"));
  const auto bar = umbriel::resolveLayerRules(cfg, "bar", umbriel::LayerShellLayer::Top, 0);
  CHECK(bar.backdropEffect == "lens" && bar.cornerRadius == 8);
  CHECK(umbriel::resolveLayerRules(cfg, "panel", umbriel::LayerShellLayer::Top, 0).backdropEffect == "off");
  const auto& preset = cfg.effects.presets.at(0);
  CHECK_EQ(preset.backdropInput.padding, 76);
  CHECK(preset.glass && preset.glass->bezel == 44 && preset.glass->refraction == -70);
  CHECK(preset.glass->highlight == 0.8 && preset.glass->outline == 0.25);
  CHECK(preset.glass->tint[0] == 1.0F && preset.glass->tint[1] == 0.0F);
  tree.write("config.toml", base.substr(0, base.find("outline")) + "outline = 2.0\n" + rules);
  const auto changed = store.reload();
  CHECK(changed.success && changed.effects.effects && changed.effects.layerEffects);
  CHECK(containsDiagnostic(store, "outline"));
  CHECK(store.config().effects.presets.at(0).glass->outline == 1.0);
}

UMBRIEL_TEST(titleBarActionDefaultsAndOverrides) {
  const TempConfig file;
  file.write("[appearance.title_bar]\nmode = \"on\"\n");
  ConfigStore& store = umbriel::configStore();
  store.setRootPath(file.path(), true);
  CHECK(store.reload().success);
  const auto& defaults = store.config().appearance.titleBar.actions;
  CHECK(defaults.doubleClick.has_value());
  CHECK_EQ(defaults.doubleClick->action, umbriel::KeybindAction::ToggleMaximize);
  CHECK(!defaults.middleClick.has_value());
  CHECK(!defaults.rightClick.has_value());
  CHECK(!defaults.scrollUp.has_value());
  CHECK(!defaults.scrollDown.has_value());

  file.write(
      "[appearance.title_bar.actions]\n"
      "double_click = \"\"\n"
      "middle_click = \"window-close\"\n"
      "right_click = \"window-toggle-floating\"\n"
      "scroll_up = \"workspace-previous\"\n"
      "scroll_down = \"workspace-next\"\n"
  );
  CHECK(store.reload().success);
  const auto& custom = store.config().appearance.titleBar.actions;
  CHECK(!custom.doubleClick.has_value());
  CHECK(custom.middleClick.has_value());
  CHECK_EQ(custom.middleClick->action, umbriel::KeybindAction::WindowClose);
  CHECK(custom.rightClick.has_value());
  CHECK_EQ(custom.rightClick->action, umbriel::KeybindAction::ToggleFloating);
  CHECK(custom.scrollUp.has_value());
  CHECK_EQ(custom.scrollUp->action, umbriel::KeybindAction::WorkspacePrevious);
  CHECK(custom.scrollDown.has_value());
  CHECK_EQ(custom.scrollDown->action, umbriel::KeybindAction::WorkspaceNext);

  file.write("[appearance.title_bar.actions]\nmiddle_click = \"not-a-real-action\"\n");
  CHECK(store.reload().success);
  CHECK(!store.config().appearance.titleBar.actions.middleClick.has_value());
  CHECK(containsDiagnostic(store, "invalid appearance.title_bar.actions.middle_click"));

  file.write(
      "[[scratchpad]]\n"
      "name = \"term\"\n"
      "[appearance.title_bar.actions]\n"
      "middle_click = \"scratchpad-toggle term\"\n"
  );
  CHECK(store.reload().success);
  CHECK(store.config().appearance.titleBar.actions.middleClick.has_value());
  CHECK_EQ(store.config().appearance.titleBar.actions.middleClick->action, umbriel::KeybindAction::ScratchpadToggle);
  const auto* scratchpadArg =
      umbriel::payloadIf<umbriel::ScratchpadArg>(*store.config().appearance.titleBar.actions.middleClick);
  CHECK(scratchpadArg != nullptr);
  CHECK_EQ(scratchpadArg->name, "term");
}

int main() { return RUN_TESTS(); }
