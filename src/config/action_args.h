#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace umbriel {

  // What an action's arguments are, one kind per grammar. The word grammar, the IPC action request, completion, help
  // and the cheatsheet all read `actionArgSpec`.
  enum class ActionArgKind : uint8_t {
    None,
    Screenshot,
    ScreenshotOutput,
    Command,
    Submap,
    Fraction,
    Workspace,
    WorkspaceSwitch,
    WorkspaceDestination,
    WorkspaceMoveToOutput,
    WorkspaceReturnHome,
    Output,
    OptionalOutput,
    OptionalScratchpad,
    WindowId,
    OptionalWindowId,
    FractionDelta,
    LayoutMode,
    ArrangeLayout,
    WindowRegion,
    ColumnDisplay,
    Index,
    SkipConfirmation,
    OverviewMode,
    WindowSwitcher,
    WindowEffectSet,
    WindowEffectCycle,
    ScreenEffectSet,
    ScreenEffectCycle,
    CursorEffectSet,
    CursorEffectCycle,
    SdrWhite,
    WindowMoveTo,
    WindowMoveBy,
    WindowOpacitySet,
    WindowOpacityModify,
    WindowMoveSplit,
    DwellClickMode,
  };

  inline constexpr std::string_view kActionFlagOutputWord = "--output";
  inline constexpr std::string_view kActionFlagWindowWord = "--window";
  inline constexpr std::string_view kActionFlagIndexWord = "--index";
  inline constexpr std::string_view kActionFlagCreateWord = "--create";
  inline constexpr std::string_view kActionFlagPullWord = "--pull";
  inline constexpr std::string_view kActionFlagAllWord = "--all";
  inline constexpr unsigned kActionFlagOutput = 1U << 0;
  inline constexpr unsigned kActionFlagWindow = 1U << 1;
  inline constexpr unsigned kActionFlagIndex = 1U << 2;
  inline constexpr unsigned kActionFlagCreate = 1U << 3;
  inline constexpr unsigned kActionFlagPull = 1U << 4;
  inline constexpr unsigned kActionFlagAll = 1U << 5;

  struct ActionFlagSpec {
    unsigned mask = 0;
    std::string_view word;
    // The same argument as an IPC request field. Empty for `--index`, whose request form is a numeric `workspace`.
    std::string_view field;
    bool takesValue = false;
  };
  inline constexpr std::array<ActionFlagSpec, 6> kActionFlags{{
      {.mask = kActionFlagOutput, .word = kActionFlagOutputWord, .field = "output", .takesValue = true},
      {.mask = kActionFlagWindow, .word = kActionFlagWindowWord, .field = "window", .takesValue = true},
      {.mask = kActionFlagIndex, .word = kActionFlagIndexWord, .field = "", .takesValue = true},
      {.mask = kActionFlagCreate, .word = kActionFlagCreateWord, .field = "create"},
      {.mask = kActionFlagPull, .word = kActionFlagPullWord, .field = "pull"},
      {.mask = kActionFlagAll, .word = kActionFlagAllWord, .field = "all"},
  }};
  // The flag a word selects, or null when it is no argument flag.
  const ActionFlagSpec* findActionFlag(std::string_view word);

  struct ActionArgSpec {
    // Argument syntax for help and diagnostics, empty for actions that take no arguments. docs/user/actions.md renders
    // it verbatim.
    std::string_view usage;
    // The IPC request fields that stand for the positional words, in word order; unused entries are empty.
    std::array<std::string_view, 3> fields{};
    // Positional words, which exclude flags and their values. A workspace selector may be all flags.
    size_t minWords = 0;
    // Unset for an open-ended tail.
    std::optional<size_t> maxWords = 0;
    unsigned flags = 0;
  };
  // Screenshot options are not part of `flags`; screenshotOptionSpecs() describes them.
  ActionArgSpec actionArgSpec(ActionArgKind kind);

  // `session-quit`'s only word.
  inline constexpr std::string_view kSkipConfirmationWord = "skip-confirmation";
  // `overview-open` and `overview-toggle`: the window spread, matching the overview event's `mode`.
  inline constexpr std::string_view kOverviewSpreadWord = "spread";
  inline constexpr std::string_view kSwitcherScopes[] = {"all", "output", "workspace", "current"};
  inline constexpr std::string_view kSwitcherReverse = "reverse";
  // `workspace-set-layout`'s cycle keyword.
  inline constexpr std::string_view kLayoutModeToggleWord = "toggle";
  // `window-set-opacity`'s reset keyword.
  inline constexpr std::string_view kOpacityResetWord = "reset";
  // `workspace-move-to-output`'s destination word for the output under the pointer.
  inline constexpr std::string_view kCurrentOutputWord = "current";
  bool validActionFraction(double fraction);
  // A signed, non-zero extent change of at most 0.9.
  bool validActionFractionDelta(double delta);
  // A signed divider travel; unlike a delta it may be zero, which skips its axis.
  bool validActionSplitTravel(double travel);
  bool validActionOpacity(double opacity);
  bool validActionOpacityDelta(double delta);
  // The span the config's `output.<name>.sdr_white` accepts.
  bool validSdrWhiteNits(double nits);

} // namespace umbriel
