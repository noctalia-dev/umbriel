#pragma once

#include "config/keybind_action.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  enum class ScreenshotOption : uint8_t {
    FreezeScreen,
    ConfirmRegion,
    RememberLastRegion,
    ShowCursor,
    Annotate,
    SkipAnnotateOnCopySave,
    SaveToFile,
    CopyToClipboard,
    PipeToCommand,
    PipeCommand,
    Directory,
    FilenamePattern,
    AppendModeSuffix,
    Format,
    Quality,
  };

  struct ScreenshotOptionSpec {
    enum class Kind : uint8_t { Switch, Text, Format, Quality };
    // Capture options shape the capture itself. Umbriel or a shell can deliver; only a shell has the rest.
    enum class Scope : uint8_t { Capture, Deliver, Shell };
    ScreenshotOption option;
    // Follows `--`, and `--no-` for a switch. With underscores it is the IPC field.
    std::string_view name;
    std::string_view value;
    std::string_view summary;
    Kind kind;
    Scope scope;
    bool regionOnly = false;
  };
  std::span<const ScreenshotOptionSpec> screenshotOptionSpecs();
  inline constexpr std::array<std::string_view, 4> kScreenshotFormats{"png", "jpeg", "webp", "jxl"};

  struct ScreenshotArg {
    struct Option {
      ScreenshotOption option;
      // "true" or "false" for a switch.
      std::string value;
      bool operator==(const Option&) const = default;
    };

    std::string output;
    std::string pipe;
    bool pick = false;
    // Only the options given, so the rest keep their configured values.
    std::vector<Option> options;

    const std::string* value(ScreenshotOption option) const {
      const auto it = std::ranges::find(options, option, &Option::option);
      return it == options.end() ? nullptr : &it->value;
    }
    bool enabled(ScreenshotOption option, bool fallback) const {
      const auto* given = value(option);
      return given == nullptr ? fallback : *given == "true";
    }
    bool operator==(const ScreenshotArg&) const = default;
  };

  // Screenshot actions read these beside their option table.
  inline constexpr std::string_view kScreenshotPipeWord = "--pipe";
  inline constexpr std::string_view kScreenshotPickWord = "--pick";

  // The option a `--name` or `--no-name` word selects, or null. `on` is false for the latter.
  const ScreenshotOptionSpec* findScreenshotOption(std::string_view word, bool& on);
  // Whether a screenshot action takes this option beside the arguments already given.
  bool screenshotOptionAllowed(const ScreenshotOptionSpec& spec, KeybindAction action, const ScreenshotArg& arg);
  // Why these screenshot arguments cannot be used together, or null.
  const char* screenshotArgError(KeybindAction action, const ScreenshotArg& arg);
  // The arguments as action words.
  std::string screenshotArgText(const ScreenshotArg& arg);

} // namespace umbriel
