#include "config/screenshot_options.h"

#include <charconv>
#include <format>
#include <system_error>

namespace umbriel {

  std::span<const ScreenshotOptionSpec> screenshotOptionSpecs() {
    using enum ScreenshotOptionSpec::Kind;
    using enum ScreenshotOptionSpec::Scope;
    using Option = ScreenshotOption;
    static constexpr std::array kSpecs{
        ScreenshotOptionSpec{
            Option::FreezeScreen, "freeze-screen", "", "Freeze the screen while selecting", Switch, Capture
        },
        ScreenshotOptionSpec{
            Option::ConfirmRegion, "confirm-region", "", "Wait for confirmation after selecting", Switch, Capture, true
        },
        ScreenshotOptionSpec{
            Option::RememberLastRegion, "remember-last-region", "", "Start from the last region", Switch, Shell, true
        },
        ScreenshotOptionSpec{Option::ShowCursor, "show-cursor", "", "Include the pointer", Switch, Shell},
        ScreenshotOptionSpec{Option::Annotate, "annotate", "", "Open the shell's editor", Switch, Shell},
        ScreenshotOptionSpec{
            Option::SkipAnnotateOnCopySave, "skip-annotate-on-copy-save", "", "Skip the editor after Ctrl+C or Ctrl+S",
            Switch, Shell, true
        },
        ScreenshotOptionSpec{Option::SaveToFile, "save-to-file", "", "Save a file", Switch, Deliver},
        ScreenshotOptionSpec{
            Option::CopyToClipboard, "copy-to-clipboard", "", "Copy to the clipboard", Switch, Deliver
        },
        ScreenshotOptionSpec{
            Option::PipeToCommand, "pipe-to-command", "", "Run the shell's screenshot command", Switch, Shell
        },
        ScreenshotOptionSpec{
            Option::PipeCommand, "pipe-command", "<command>", "Set the shell's screenshot command", Text, Shell
        },
        ScreenshotOptionSpec{Option::Directory, "directory", "<dir>", "Save in this directory", Text, Deliver},
        ScreenshotOptionSpec{Option::FilenamePattern, "filename-pattern", "<pattern>", "Name the file", Text, Shell},
        ScreenshotOptionSpec{
            Option::AppendModeSuffix, "append-mode-suffix", "", "Add the capture kind to the name", Switch, Shell
        },
        ScreenshotOptionSpec{
            Option::Format, "format", "<png|jpeg|webp|jxl>", "Choose the image format",
            ScreenshotOptionSpec::Kind::Format, Shell
        },
        ScreenshotOptionSpec{
            Option::Quality, "quality", "<1-100>", "Set the image quality", ScreenshotOptionSpec::Kind::Quality, Shell
        },
    };
    // Callers index the specs by option.
    static_assert([] {
      for (size_t i = 0; i < kSpecs.size(); ++i) {
        if (static_cast<size_t>(kSpecs[i].option) != i) {
          return false;
        }
      }
      return kSpecs.size() == static_cast<size_t>(Option::Quality) + 1;
    }());
    return kSpecs;
  }

  const ScreenshotOptionSpec* findScreenshotOption(std::string_view word, bool& on) {
    on = true;
    if (!word.starts_with("--")) {
      return nullptr;
    }
    word.remove_prefix(2);
    const auto specs = screenshotOptionSpecs();
    auto spec = std::ranges::find(specs, word, &ScreenshotOptionSpec::name);
    if (spec == specs.end() && word.starts_with("no-")) {
      on = false;
      spec = std::ranges::find_if(specs, [name = word.substr(3)](const ScreenshotOptionSpec& candidate) {
        return candidate.name == name && candidate.kind == ScreenshotOptionSpec::Kind::Switch;
      });
    }
    return spec == specs.end() ? nullptr : &*spec;
  }

  bool screenshotOptionAllowed(const ScreenshotOptionSpec& spec, KeybindAction action, const ScreenshotArg& arg) {
    using Scope = ScreenshotOptionSpec::Scope;
    const bool region = action == KeybindAction::ScreenshotRegion;
    if (spec.scope == Scope::Capture) {
      return region || (arg.pick && !spec.regionOnly);
    }
    // A piped capture goes straight to its command.
    return arg.pipe.empty() && (region || !spec.regionOnly);
  }

  const char* screenshotArgError(KeybindAction action, const ScreenshotArg& arg) {
    const auto blank = [](const std::string& text) {
      return text.contains('\0') || text.find_first_not_of(" \t\r\n") == std::string::npos;
    };
    if (!arg.pipe.empty() && blank(arg.pipe)) {
      return "invalid pipe command";
    }
    if (arg.pick && (action != KeybindAction::ScreenshotOutput || !arg.output.empty())) {
      return "pick applies only to screenshot-output without an output";
    }
    for (const auto& given : arg.options) {
      const auto& spec = screenshotOptionSpecs()[static_cast<size_t>(given.option)];
      if (!screenshotOptionAllowed(spec, action, arg)) {
        return arg.pipe.empty() ? "an option does not apply to this action" : "an option does not apply with pipe";
      }
      switch (spec.kind) {
      case ScreenshotOptionSpec::Kind::Switch:
        break;
      case ScreenshotOptionSpec::Kind::Text:
        if (blank(given.value)) {
          return "an option has an empty or invalid value";
        }
        break;
      case ScreenshotOptionSpec::Kind::Format:
        if (!std::ranges::contains(kScreenshotFormats, given.value)) {
          return "format must be png, jpeg, webp or jxl";
        }
        break;
      case ScreenshotOptionSpec::Kind::Quality: {
        int quality = 0;
        const char* end = given.value.data() + given.value.size();
        const auto parsed = std::from_chars(given.value.data(), end, quality);
        if (parsed.ec != std::errc{} || parsed.ptr != end || quality < 1 || quality > 100) {
          return "quality must be 1 to 100";
        }
        break;
      }
      }
    }
    return nullptr;
  }

  std::string screenshotArgText(const ScreenshotArg& arg) {
    std::string text;
    const auto append = [&text](std::string_view word) {
      if (!text.empty()) {
        text += ' ';
      }
      text += word;
    };
    if (!arg.output.empty()) {
      append(arg.output);
    }
    if (arg.pick) {
      append(kScreenshotPickWord);
    }
    for (const auto& given : arg.options) {
      const auto& spec = screenshotOptionSpecs()[static_cast<size_t>(given.option)];
      const bool toggle = spec.kind == ScreenshotOptionSpec::Kind::Switch;
      append(std::format("--{}{}", toggle && given.value == "false" ? "no-" : "", spec.name));
      if (spec.kind == ScreenshotOptionSpec::Kind::Text) {
        append(std::format("'{}'", given.value));
      } else if (!toggle) {
        append(given.value);
      }
    }
    if (!arg.pipe.empty()) {
      append(kScreenshotPipeWord);
      append(std::format("'{}'", arg.pipe));
    }
    return text;
  }

} // namespace umbriel
