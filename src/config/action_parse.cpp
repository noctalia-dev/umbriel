#include "config/action_parse.h"

#include "config/effect_actions.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <ranges>
#include <system_error>
#include <utility>

namespace umbriel {

  namespace {

    constexpr std::string_view kActionSpace = " \t\n\r";

    bool isActionSpace(char character) { return kActionSpace.contains(character); }

    // An action's argument words, sorted into positional words and the flags its kind allows.
    struct ActionWords {
      std::vector<std::string_view> positional;
      std::string_view output;
      std::string_view window;
      std::string_view index;
      bool create = false;
      bool pull = false;
      bool all = false;

      std::string_view* value(unsigned flag) {
        switch (flag) {
        case kActionFlagOutput:
          return &output;
        case kActionFlagWindow:
          return &window;
        case kActionFlagIndex:
          return &index;
        default:
          return nullptr;
        }
      }
      bool* toggle(unsigned flag) {
        switch (flag) {
        case kActionFlagCreate:
          return &create;
        case kActionFlagPull:
          return &pull;
        case kActionFlagAll:
          return &all;
        default:
          return nullptr;
        }
      }
      // The first positional word, empty when an optional one is left out.
      std::string_view word() const { return positional.empty() ? std::string_view{} : positional.front(); }
    };

    // A word starting with "--" is always a flag; value flags consume the next word. Empty words, unknown or repeated
    // flags, value flags without a value, and a positional count the kind does not take are rejected.
    std::optional<ActionWords> splitActionWords(std::span<const std::string> words, const ActionArgSpec& args) {
      ActionWords result;
      for (size_t i = 0; i < words.size(); ++i) {
        const std::string_view word = words[i];
        if (word.empty()) {
          return std::nullopt;
        }
        if (!word.starts_with("--")) {
          result.positional.push_back(word);
          continue;
        }
        const ActionFlagSpec* flag = findActionFlag(word);
        if (flag == nullptr || (args.flags & flag->mask) == 0U) {
          return std::nullopt;
        }
        if (!flag->takesValue) {
          bool* slot = result.toggle(flag->mask);
          if (slot == nullptr || std::exchange(*slot, true)) {
            return std::nullopt;
          }
          continue;
        }
        std::string_view* slot = result.value(flag->mask);
        if (slot == nullptr || !slot->empty() || i + 1 >= words.size() || words[i + 1].empty()) {
          return std::nullopt;
        }
        *slot = words[++i];
      }
      const size_t count = result.positional.size();
      if (count < args.minWords || (args.maxWords && count > *args.maxWords)) {
        return std::nullopt;
      }
      return result;
    }

    bool selectsWorkspace(const ActionWords& split, size_t position) {
      return split.positional.size() > position || !split.index.empty() || !split.output.empty();
    }

    // Disjoint workspace selector: the word at `position` is always a global name; `--index <1..64>` is always an
    // output-local position (with optional `--output`). `--create` and `--pull` apply only to global names. A bare
    // all-digit word never falls back to a position, so a binding keeps its meaning when a workspace with that name
    // appears.
    std::optional<WorkspaceArg> parseWorkspaceSelector(const ActionWords& split, size_t position) {
      const bool named = split.positional.size() > position;
      if (named != split.index.empty()) {
        return std::nullopt;
      }
      WorkspaceArg workspace;
      if (!named) {
        const std::optional<size_t> parsed = workspaceSelectorIndex(split.index);
        if (split.create || split.pull || !parsed) {
          return std::nullopt;
        }
        workspace.reference = WorkspaceIndex{*parsed};
        workspace.output = split.output;
        return workspace;
      }
      if (!split.output.empty()) {
        return std::nullopt;
      }
      workspace.reference = WorkspaceName{std::string(split.positional[position])};
      workspace.create = split.create;
      workspace.pull = split.pull;
      return workspace;
    }

    template <typename Number> std::optional<Number> parseNumber(std::string_view text) {
      Number number{};
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
      if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
      }
      return number;
    }

    // std::from_chars rejects a leading '+', so it is stripped first.
    template <typename Number> std::optional<Number> parseSigned(std::string_view text) {
      if (text.starts_with('+')) {
        text.remove_prefix(1);
      }
      return parseNumber<Number>(text);
    }

    std::optional<KeybindPayload> parseLayoutMode(const ActionWords& split) {
      if (split.positional.size() == 1) {
        if (const auto mode = layoutModeNamed(split.word())) {
          return LayoutModeArg{.mode = mode, .toggleSequence = {}};
        }
      }
      if (split.word() != kLayoutModeToggleWord) {
        return std::nullopt;
      }
      LayoutModeArg arg;
      for (const std::string_view name : split.positional | std::views::drop(1)) {
        const auto mode = layoutModeNamed(name);
        if (!mode || std::ranges::contains(arg.toggleSequence, *mode)) {
          return std::nullopt;
        }
        arg.toggleSequence.push_back(*mode);
      }
      if (arg.toggleSequence.size() == 1) {
        return std::nullopt;
      }
      return arg;
    }

    std::optional<KeybindPayload> parseWindowMoveTo(const ActionWords& split) {
      const auto anchor = windowPositionAnchorFromName(split.positional[0]);
      const auto x = parseSigned<int>(split.positional[1]);
      const auto y = parseSigned<int>(split.positional[2]);
      if (!anchor || !x || !y) {
        return std::nullopt;
      }
      return WindowMoveToArg{.id = std::string(split.window), .position = {.x = *x, .y = *y, .anchor = *anchor}};
    }

    std::optional<KeybindPayload> parseWindowSwitcher(const ActionWords& split) {
      WindowSwitcherArg arg;
      for (const std::string_view word : split.positional) {
        if (arg.scope.empty() && std::ranges::contains(kSwitcherScopes, word)) {
          arg.scope = word;
        } else if (word != kSwitcherReverse || std::exchange(arg.reverse, true)) {
          return std::nullopt;
        }
      }
      return arg;
    }

    std::optional<ScreenshotArg> parseScreenshot(const ActionSpec& spec, std::span<const std::string> words) {
      ScreenshotArg arg;
      for (size_t i = 0; i < words.size(); ++i) {
        const std::string_view word = words[i];
        if (!word.starts_with("--")) {
          if (word.empty() || spec.argKind != ActionArgKind::ScreenshotOutput || !arg.output.empty()) {
            return std::nullopt;
          }
          arg.output = word;
          continue;
        }
        if (word == kScreenshotPickWord) {
          if (std::exchange(arg.pick, true)) {
            return std::nullopt;
          }
          continue;
        }
        const bool pipe = word == kScreenshotPipeWord;
        bool on = true;
        const auto* option = findScreenshotOption(word, on);
        if (!pipe && (option == nullptr || arg.value(option->option) != nullptr)) {
          return std::nullopt;
        }
        if (!pipe && option->kind == ScreenshotOptionSpec::Kind::Switch) {
          arg.options.push_back({option->option, on ? "true" : "false"});
          continue;
        }
        if (i + 1 >= words.size() || words[i + 1].empty() || (pipe && !arg.pipe.empty())) {
          return std::nullopt;
        }
        const std::string& value = words[++i];
        if (pipe) {
          arg.pipe = value;
        } else {
          arg.options.push_back({option->option, value});
        }
      }
      // The order they were typed in means nothing.
      std::ranges::sort(arg.options, {}, &ScreenshotArg::Option::option);
      return screenshotArgError(spec.action, arg) == nullptr ? std::optional(std::move(arg)) : std::nullopt;
    }

    // A command is the words joined with spaces. None of them is a flag.
    std::optional<KeybindPayload> parseCommand(std::span<const std::string> words) {
      std::string command;
      for (const auto& word : words) {
        if (!command.empty()) {
          command += ' ';
        }
        command += word;
      }
      if (command.empty()) {
        return std::nullopt;
      }
      return SpawnArg{.command = std::move(command)};
    }

    std::optional<KeybindPayload> parseActionPayload(const ActionSpec& spec, std::span<const std::string> words) {
      if (spec.argKind == ActionArgKind::Command) {
        return parseCommand(words);
      }
      if (spec.argKind == ActionArgKind::Screenshot || spec.argKind == ActionArgKind::ScreenshotOutput) {
        return parseScreenshot(spec, words);
      }
      const auto split = splitActionWords(words, actionArgSpec(spec.argKind));
      if (!split) {
        return std::nullopt;
      }
      const std::string_view word = split->word();
      switch (spec.argKind) {
      case ActionArgKind::Command:
      case ActionArgKind::Screenshot:
      case ActionArgKind::ScreenshotOutput:
        break;
      case ActionArgKind::None:
        return std::monostate{};
      case ActionArgKind::Submap:
        if (validSubmapName(word)) {
          return SubmapArg{.name = std::string(word)};
        }
        break;
      case ActionArgKind::Fraction:
        if (const auto fraction = parseNumber<double>(word); fraction && validActionFraction(*fraction)) {
          return FractionArg{.fraction = *fraction};
        }
        break;
      case ActionArgKind::FractionDelta:
        if (const auto delta = parseSigned<double>(word); delta && validActionFractionDelta(*delta)) {
          return FractionArg{.fraction = *delta};
        }
        break;
      case ActionArgKind::Workspace:
      case ActionArgKind::WorkspaceSwitch:
      case ActionArgKind::WorkspaceDestination:
        if (auto workspace = parseWorkspaceSelector(*split, 0)) {
          return std::move(*workspace);
        }
        break;
      case ActionArgKind::WorkspaceMoveToOutput: {
        WorkspaceMoveToOutputArg arg{.destination = std::string(word), .workspace = std::nullopt};
        if (selectsWorkspace(*split, 1)) {
          arg.workspace = parseWorkspaceSelector(*split, 1);
          if (!arg.workspace) {
            break;
          }
        }
        return arg;
      }
      case ActionArgKind::WorkspaceReturnHome: {
        WorkspaceReturnHomeArg arg{.workspace = std::nullopt, .all = split->all};
        if (selectsWorkspace(*split, 0)) {
          arg.workspace = parseWorkspaceSelector(*split, 0);
          if (arg.all || !arg.workspace) {
            break;
          }
        }
        return arg;
      }
      case ActionArgKind::WindowEffectSet:
      case ActionArgKind::WindowEffectCycle:
      case ActionArgKind::ScreenEffectSet:
      case ActionArgKind::ScreenEffectCycle:
      case ActionArgKind::CursorEffectSet:
      case ActionArgKind::CursorEffectCycle:
        return effectPayload(
            spec.argKind, std::string(word), std::string(split->window.empty() ? split->output : split->window)
        );
      case ActionArgKind::Output:
      case ActionArgKind::OptionalOutput:
        return OutputArg{.output = std::string(word)};
      case ActionArgKind::OptionalScratchpad:
        return ScratchpadArg{.name = std::string(word)};
      case ActionArgKind::WindowId:
      case ActionArgKind::OptionalWindowId:
        return WindowIdArg{.id = std::string(word)};
      case ActionArgKind::WindowRegion:
        if (const auto region = windowRegionNamed(word)) {
          return WindowRegionArg{.region = *region};
        }
        break;
      case ActionArgKind::DwellClickMode:
        if (const auto mode = dwellClickModeNamed(word)) {
          return DwellClickModeArg{.mode = *mode};
        }
        break;
      case ActionArgKind::ColumnDisplay:
        if (const auto display = columnDisplayNamed(word)) {
          return ColumnDisplayArg{.display = *display};
        }
        break;
      case ActionArgKind::Index:
        if (const auto index = parseNumber<int>(word); index && *index != 0) {
          return IndexArg{.index = *index};
        }
        break;
      case ActionArgKind::SkipConfirmation:
        if (word.empty() || word == kSkipConfirmationWord) {
          return QuitArg{.skipConfirmation = !word.empty()};
        }
        break;
      case ActionArgKind::WindowSwitcher:
        return parseWindowSwitcher(*split);
      case ActionArgKind::OverviewMode:
        if (word.empty() || word == kOverviewSpreadWord) {
          return OverviewModeArg{.spread = !word.empty()};
        }
        break;
      case ActionArgKind::SdrWhite:
        if (const auto nits = parseNumber<double>(word); nits && validSdrWhiteNits(*nits)) {
          return SdrWhiteArg{.nits = *nits, .output = std::string(split->output)};
        }
        break;
      case ActionArgKind::LayoutMode:
        return parseLayoutMode(*split);
      case ActionArgKind::ArrangeLayout:
        if (const auto mode = layoutModeNamed(word); mode && *mode != LayoutMode::Stacking) {
          return ArrangeLayoutArg{.mode = *mode};
        }
        break;
      case ActionArgKind::WindowMoveTo:
        return parseWindowMoveTo(*split);
      case ActionArgKind::WindowMoveBy: {
        const auto deltaX = parseSigned<int>(word);
        const auto deltaY = parseSigned<int>(split->positional[1]);
        if (deltaX && deltaY) {
          return WindowMoveByArg{.id = std::string(split->window), .deltaX = *deltaX, .deltaY = *deltaY};
        }
        break;
      }
      case ActionArgKind::WindowMoveSplit: {
        const std::string_view second = split->positional[1];
        const auto deltaX = parseSigned<double>(word);
        const auto deltaY = parseSigned<double>(second);
        if (deltaX
            && deltaY
            && validActionSplitTravel(*deltaX)
            && validActionSplitTravel(*deltaY)
            && !word.starts_with("+-")
            && !second.starts_with("+-")) {
          return WindowMoveSplitArg{.deltaX = *deltaX, .deltaY = *deltaY};
        }
        break;
      }
      case ActionArgKind::WindowOpacitySet: {
        const auto opacity = parseNumber<double>(word);
        if (word == kOpacityResetWord || (opacity && validActionOpacity(*opacity))) {
          return WindowOpacitySetArg{.id = std::string(split->window), .opacity = opacity};
        }
        break;
      }
      case ActionArgKind::WindowOpacityModify:
        if (const auto delta = parseSigned<double>(word);
            delta && !word.starts_with("+-") && validActionOpacityDelta(*delta)) {
          return WindowOpacityModifyArg{.id = std::string(split->window), .delta = *delta};
        }
        break;
      }
      return std::nullopt;
    }

  } // namespace

  bool splitActionString(std::string_view text, std::vector<std::string>& words) {
    words.clear();
    std::string word;
    bool inWord = false;
    for (size_t index = 0; index < text.size(); ++index) {
      const char character = text[index];
      if (isActionSpace(character)) {
        if (inWord) {
          words.push_back(std::move(word));
          word.clear();
          inWord = false;
        }
        continue;
      }
      inWord = true;
      if (character == '\'') {
        const size_t close = text.find('\'', index + 1);
        if (close == std::string_view::npos) {
          return false;
        }
        word.append(text.substr(index + 1, close - index - 1));
        index = close;
      } else if (character == '"') {
        bool closed = false;
        for (++index; index < text.size(); ++index) {
          if (text[index] == '"') {
            closed = true;
            break;
          }
          if (text[index] == '\\' && index + 1 < text.size() && (text[index + 1] == '"' || text[index + 1] == '\\')) {
            ++index;
          }
          word.push_back(text[index]);
        }
        if (!closed) {
          return false;
        }
      } else if (character == '\\') {
        if (index + 1 >= text.size()) {
          return false;
        }
        word.push_back(text[++index]);
      } else {
        word.push_back(character);
      }
    }
    if (inWord) {
      words.push_back(std::move(word));
    }
    return true;
  }

  ActionParseResult parseActionWords(std::span<const std::string> words, Keybind& output) {
    const ActionSpec* spec = words.empty() ? nullptr : findActionSpec(words.front());
    if (spec == nullptr) {
      return {};
    }
    auto payload = parseActionPayload(*spec, words.subspan(1));
    if (!payload) {
      return {.spec = spec};
    }
    output.action = spec->action;
    output.payload = std::move(*payload);
    return {.spec = spec, .success = true};
  }

  ActionParseResult parseAction(std::string_view value, Keybind& output) {
    const size_t start = value.find_first_not_of(kActionSpace);
    if (start == std::string_view::npos) {
      return {};
    }
    const size_t end = value.find_first_of(kActionSpace, start);
    const std::string_view name = value.substr(start, end == std::string_view::npos ? end : end - start);
    std::vector<std::string> words;
    // A command keeps its raw text after the separating whitespace, so its own quoting and escapes, including a
    // trailing escaped space, reach the shell unchanged.
    if (const ActionSpec* spec = findActionSpec(name); spec != nullptr && spec->argKind == ActionArgKind::Command) {
      words.emplace_back(name);
      if (end != std::string_view::npos) {
        std::string_view rest = value.substr(end);
        rest.remove_prefix(std::min(rest.find_first_not_of(kActionSpace), rest.size()));
        if (!rest.empty()) {
          words.emplace_back(rest);
        }
      }
    } else if (!splitActionString(value, words)) {
      return {.spec = words.empty() ? nullptr : findActionSpec(words.front())};
    }
    return parseActionWords(words, output);
  }

} // namespace umbriel
