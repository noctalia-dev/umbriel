#pragma once

// Keybind vocabulary and the pure text-to-struct parsers over it. Split out of
// config.h so the parsing can be exercised without loading a config file.

#include "config/effects.h"
#include "config/layout.h"
#include "config/window_position.h"
#include "config/window_region.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace umbriel {

  inline constexpr size_t kMaxWorkspaces = 64;

  enum class WheelDirection {
    None,
    Up,
    Down,
    Left,
    Right,
  };

  enum class KeybindAction {
    None,
    Spawn,
    WindowClose,
    WindowKill,
    WindowMinimize,
    WindowRestoreMinimized,
    WorkspaceToggleShowDesktop,
    SessionLock,
    SessionQuit,
    WindowFocusLeft,
    WindowFocusRight,
    WindowFocusOrOutputLeft,
    WindowFocusOrOutputRight,
    WindowFocusUp,
    WindowFocusDown,
    WindowFocusOrWorkspaceUp,
    WindowFocusOrWorkspaceDown,
    WindowFocusSwitchFloating,
    WindowFocusOrOutputUp,
    WindowFocusOrOutputDown,
    ColumnMoveLeft,
    ColumnMoveRight,
    ColumnMoveToWorkspace,
    ColumnMoveToWorkspaceNext,
    ColumnMoveToWorkspacePrevious,
    WindowMoveOrOutputLeft,
    WindowMoveOrOutputRight,
    WindowMoveUp,
    WindowMoveDown,
    WindowMoveLeft,
    WindowMoveRight,
    WindowMoveOrWorkspaceUp,
    WindowMoveOrWorkspaceDown,
    WindowMoveOrOutputUp,
    WindowMoveOrOutputDown,
    WindowConsumeLeft,
    WindowConsumeOrExpelLeft,
    WindowConsumeRight,
    WindowConsumeOrExpelRight,
    WindowConsumeFromLeft,
    WindowConsumeFromRight,
    WindowCyclePrimaryExtent,
    WindowCyclePrimaryExtentBack,
    WindowSetPrimaryExtent,
    ToggleMaximize,
    ToggleMaximizeToEdges,
    ToggleFullscreen,
    ToggleWindowedFullscreen,
    ToggleFloating,
    TogglePinned,
    WindowFocusNext,
    WorkspaceSwitch,
    WindowMoveToWorkspace,
    WindowMoveToWorkspaceSilent,
    WindowMoveToWorkspaceSilentNext,
    WindowMoveToWorkspaceSilentPrevious,
    WindowMoveToWorkspaceNext,
    WindowMoveToWorkspacePrevious,
    ConfigReload,
    CursorHide,
    CursorShow,
    ZoomIn,
    ZoomOut,
    ZoomReset,
    ScreenCastClear,
    ScreenCastSetOutput,
    ScreenCastSetWindow,
    ScreenCastFollowWindow,
    ScreenCastFollowOutput,
    ScreenCastFollowStop,
    KeyboardLayoutNext,
    KeyboardLayoutSet,
    ShortcutsInhibitToggle,
    LayoutScrollDrag,
    LayoutScrollLeft,
    LayoutScrollRight,
    LayoutScrollUp,
    LayoutScrollDown,
    OverviewToggle,
    OverviewOpen,
    OverviewClose,
    WindowSwitcherOpen,
    WindowSwitcherClose,
    WindowSwitcherCycle,
    WindowSwitcherHold,
    CheatsheetToggle,
    CheatsheetOpen,
    CheatsheetClose,
    WindowMoveToScratchpad,
    ScratchpadToggle,
    WindowRestoreFromScratchpad,
    WindowToggleScratchpad,
    ScratchpadFocusNext,
    Submap,
    WindowFocusId,
    WindowFocusWarpId,
    WorkspaceNext,
    WorkspacePrevious,
    OutputFocusLeft,
    OutputFocusRight,
    OutputFocusUp,
    OutputFocusDown,
    OutputFocusNext,
    OutputFocusPrevious,
    WindowMoveToOutputLeft,
    WindowMoveToOutputRight,
    WindowMoveToOutputUp,
    WindowMoveToOutputDown,
    WindowMoveToOutputNext,
    WindowMoveToOutputPrevious,
    ColumnMoveToOutputLeft,
    ColumnMoveToOutputRight,
    ColumnMoveToOutputUp,
    ColumnMoveToOutputDown,
    WorkspaceMoveToOutput,
    WorkspaceMoveToOutputLeft,
    WorkspaceMoveToOutputRight,
    WorkspaceMoveToOutputUp,
    WorkspaceMoveToOutputDown,
    WorkspaceMoveToOutputNext,
    WorkspaceMoveToOutputPrevious,
    WorkspaceSwapActiveOutputLeft,
    WorkspaceSwapActiveOutputRight,
    WorkspaceSwapActiveOutputUp,
    WorkspaceSwapActiveOutputDown,
    WorkspaceSwapActiveOutputNext,
    WorkspaceSwapActiveOutputPrevious,
    WorkspaceSwap,
    WindowModifyPrimaryExtent,
    WindowCenter,
    WindowMoveTo,
    WindowMoveBy,
    WindowMoveDrag,
    WindowResizeDrag,
    WorkspaceSetLayout,
    DpmsOff,
    DpmsOn,
    OutputDisable,
    OutputEnable,
    OutputToggle,
    WorkspaceMoveDown,
    WorkspaceMoveUp,
    ColumnCenter,
    ColumnFocusFirst,
    ColumnFocusLast,
    ColumnMoveToFirst,
    ColumnMoveToLast,
    WindowFocusPrevious,
    WindowSwapNext,
    WindowSwapPrevious,
    WindowSwapLeft,
    WindowSwapRight,
    WindowSwapUp,
    WindowSwapDown,
    LayoutMasterCountIncrease,
    LayoutMasterCountDecrease,
    WindowSetSecondaryExtent,
    WindowModifySecondaryExtent,
    WindowModifyWidthLeft,
    WindowModifyWidthRight,
    WindowModifyHeightUp,
    WindowModifyHeightDown,
    WindowCycleSecondaryExtent,
    WindowCycleSecondaryExtentBack,
    WindowFocusLast,
    WorkspaceFocusLast,
    EffectBackdropSet,
    EffectBackdropCycle,
    EffectBackdropToggle,
    EffectBackdropReset,
    EffectWindowSet,
    EffectWindowCycle,
    EffectWindowToggle,
    EffectWindowReset,
    EffectBorderSet,
    EffectBorderCycle,
    EffectBorderToggle,
    EffectBorderReset,
    EffectScreenSet,
    EffectScreenCycle,
    EffectScreenToggle,
    EffectScreenReset,
    EffectCursorSet,
    EffectCursorCycle,
    EffectCursorToggle,
    EffectCursorReset,
    ColumnToggleTabbed,
    ColumnSetDisplay,
    ColumnFocusTabNext,
    ColumnFocusTabPrevious,
    ColumnFocusTab,
    ColumnMoveTabNext,
    ColumnMoveTabPrevious,
    ColumnToggleTabBar,
    ColumnShowTabBar,
    ColumnHideTabBar,
    ScratchpadWindowShowNext,
    ScratchpadWindowShowPrevious,
    ScratchpadWindowCycle,
    ScratchpadWindowCyclePrevious,
    LayoutToggleSplit,
    OutputSdrWhite,
    WindowSetRegion,
    WindowClearRegion,
    WorkspaceArrange,
    WorkspaceReturnHome,
    SpawnFloating,
    ScreenshotOutput,
    ScreenshotAll,
    ScreenshotWindow,
    ScreenshotRegion,
    WindowSetOpacity,
    WindowModifyOpacity,
    Count,
  };

  // Action payloads. Exactly one is valid for a given action, so they live in a variant.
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

  struct SpawnArg {
    std::string command;
    bool operator==(const SpawnArg&) const = default;
  };
  struct SubmapArg {
    std::string name;
    bool operator==(const SubmapArg&) const = default;
  };

  inline bool validSubmapName(std::string_view name) {
    return !name.empty() && name != "disable" && !name.contains(']');
  }

  inline bool allDigits(std::string_view word) {
    return !word.empty() && std::ranges::all_of(word, [](char value) { return value >= '0' && value <= '9'; });
  }

  // Parses a 1-based workspace position from `--index <N>`.
  inline std::optional<size_t> workspaceSelectorIndex(std::string_view word) {
    if (!allDigits(word)) {
      return std::nullopt;
    }
    size_t index = 0;
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), index);
    if (error != std::errc{} || end != word.data() + word.size() || index < 1 || index > kMaxWorkspaces) {
      return std::nullopt;
    }
    return index;
  }

  struct FractionArg {
    double fraction = 0.0;
    bool operator==(const FractionArg&) const = default;
  };
  struct WorkspaceIndex {
    size_t value = 0;
    bool operator==(const WorkspaceIndex&) const = default;
  };
  struct WorkspaceName {
    std::string value;
    bool operator==(const WorkspaceName&) const = default;
  };
  using WorkspaceReference = std::variant<WorkspaceIndex, WorkspaceName>;
  struct WorkspaceArg {
    WorkspaceReference reference;
    std::string output; // only valid with WorkspaceIndex; empty = cursor-preferred output
    bool create = false;
    bool pull = false;
    bool operator==(const WorkspaceArg&) const = default;
  };
  struct OutputArg {
    std::string output; // empty = the focused output
    bool operator==(const OutputArg&) const = default;
  };
  struct WorkspaceMoveToOutputArg {
    std::string destination;
    std::optional<WorkspaceArg> workspace; // absent = the active workspace
    bool operator==(const WorkspaceMoveToOutputArg&) const = default;
  };
  struct WorkspaceReturnHomeArg {
    std::optional<WorkspaceArg> workspace; // absent = active workspace unless `all` is set
    bool all = false;
    bool operator==(const WorkspaceReturnHomeArg&) const = default;
  };
  struct ScratchpadArg {
    std::string name; // empty = the implicit default scratchpad
    bool operator==(const ScratchpadArg&) const = default;
  };
  struct WindowIdArg {
    std::string id; // empty = the focused window
    bool operator==(const WindowIdArg&) const = default;
  };
  struct LayoutModeArg {
    std::optional<LayoutMode> mode; // nullopt toggles through toggleSequence
    std::vector<LayoutMode>
        toggleSequence; // distinct modes in toggle order; empty = scrolling, dwindle, master, stacking
    bool operator==(const LayoutModeArg&) const = default;
  };
  // A one-shot arrangement template. Unlike LayoutModeArg, this cannot toggle
  // or select stacking: it only describes geometry for a temporary layout.
  struct ArrangeLayoutArg {
    LayoutMode mode = LayoutMode::Master;
    bool operator==(const ArrangeLayoutArg&) const = default;
  };
  struct WindowRegionArg {
    WindowRegion region = WindowRegion::Left;
    bool operator==(const WindowRegionArg&) const = default;
  };
  struct ColumnDisplayArg {
    ColumnDisplay display = ColumnDisplay::Normal;
    bool operator==(const ColumnDisplayArg&) const = default;
  };
  struct IndexArg {
    int index = 1; // counted from 1, or from the end when negative
    bool operator==(const IndexArg&) const = default;
  };
  struct QuitArg {
    bool skipConfirmation = false;
    bool operator==(const QuitArg&) const = default;
  };
  struct WindowSwitcherArg {
    std::string scope;
    bool reverse = false;
    bool operator==(const WindowSwitcherArg&) const = default;
  };

  struct OverviewModeArg {
    bool spread = false; // the window spread instead of the workspace overview
    bool operator==(const OverviewModeArg&) const = default;
  };
  struct SdrWhiteArg {
    // SDR reference white in cd/m², in the same range the config's `sdr_white` accepts.
    double nits = 0.0;
    std::string output; // empty = the preferred output
    bool operator==(const SdrWhiteArg&) const = default;
  };

  struct EffectWindowArg {
    std::string name; // empty = cycle the underlying pool
    std::string id;   // empty = the focused owner
    bool operator==(const EffectWindowArg&) const = default;
  };
  struct EffectScreenArg {
    std::string name;   // empty = cycle the underlying pool
    std::string output; // empty = the preferred output
    bool operator==(const EffectScreenArg&) const = default;
  };
  struct EffectCursorArg {
    std::string name; // empty = cycle the underlying pool
    bool operator==(const EffectCursorArg&) const = default;
  };
  struct WindowMoveToArg {
    std::string id; // empty = the focused window
    WindowPosition position;
    bool operator==(const WindowMoveToArg&) const = default;
  };
  struct WindowMoveByArg {
    std::string id; // empty = the focused window
    int deltaX = 0;
    int deltaY = 0;
    bool operator==(const WindowMoveByArg&) const = default;
  };
  struct WindowOpacitySetArg {
    std::string id;                // empty = the focused window
    std::optional<double> opacity; // nullopt = reset
    bool operator==(const WindowOpacitySetArg&) const = default;
  };
  struct WindowOpacityModifyArg {
    std::string id; // empty = the focused window
    double delta = 0.0;
    bool operator==(const WindowOpacityModifyArg&) const = default;
  };

  using KeybindPayload = std::variant<
      std::monostate, SpawnArg, ScreenshotArg, SubmapArg, FractionArg, WorkspaceArg, OutputArg, ScratchpadArg,
      WindowIdArg, LayoutModeArg, ArrangeLayoutArg, ColumnDisplayArg, IndexArg, QuitArg, OverviewModeArg,
      WindowSwitcherArg, EffectWindowArg, EffectScreenArg, EffectCursorArg, SdrWhiteArg, WindowMoveToArg,
      WindowMoveByArg, WindowOpacitySetArg, WindowOpacityModifyArg, WindowRegionArg, WorkspaceMoveToOutputArg,
      WorkspaceReturnHomeArg>;

  struct Keybind {
    // What triggers the bind.
    std::string submap;
    uint32_t modifiers = 0;
    bool useMod = false;
    bool modifierOnly = false;
    bool onRelease = false;
    uint32_t keysym = 0;
    WheelDirection wheel = WheelDirection::None;
    uint32_t mouseButton = 0; // evdev BTN_* code, 0 = not a mouse bind
    bool repeat = true;
    bool allowWhenLocked = false;
    bool allowWhenInhibited = false;
    int cooldownMs = 0;

    // What it does.
    KeybindAction action = KeybindAction::None;
    KeybindPayload payload;
    // Optional layer transition after the primary action is dispatched.
    std::optional<SubmapArg> submapAfter;

    bool operator==(const Keybind&) const = default;
  };

  // Null unless the bind carries that payload alternative.
  template <typename Arg> const Arg* payloadIf(const Keybind& bind) { return std::get_if<Arg>(&bind.payload); }

  // Pops the current submap instead of pushing a new one. Recognised in both the action and matcher so a
  // default-context bind can be an emergency exit.
  inline constexpr std::string_view kSubmapResetWord = "reset";
  inline bool isSubmapReset(const SubmapArg& arg) { return arg.name == kSubmapResetWord; }

  inline bool isSubmapResetBind(const Keybind& bind) {
    const auto* arg = payloadIf<SubmapArg>(bind);
    return bind.action == KeybindAction::Submap && arg != nullptr && isSubmapReset(*arg);
  }

  inline bool isScreenshotBind(const Keybind* bind) {
    return bind != nullptr && payloadIf<ScreenshotArg>(*bind) != nullptr;
  }

  inline bool keepsCheatsheet(const Keybind& bind, bool executed = true) {
    return isScreenshotBind(&bind)
        || (executed
            && (bind.action == KeybindAction::CheatsheetToggle
                || bind.action == KeybindAction::CheatsheetOpen
                || bind.action == KeybindAction::CheatsheetClose));
  }

  // Runs for as long as the bound mouse button is held, so it can only start on a press.
  inline bool isPointerDragAction(KeybindAction action) {
    return action == KeybindAction::LayoutScrollDrag
        || action == KeybindAction::WindowMoveDrag
        || action == KeybindAction::WindowResizeDrag;
  }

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
  };

  struct ActionSpec {
    std::string_view name;  // e.g. "spawn", "workspace-switch", "window-close"
    std::string_view param; // Argument syntax for help and diagnostics, empty for actions that take no arguments.
    // One line, no trailing period. `umbriel msg --help` and docs/user/actions.md render it verbatim, and a unit test
    // fails when the doc table and this table disagree.
    std::string_view summary;
    KeybindAction action;
    ActionArgKind argKind = ActionArgKind::None;

    std::string usage() const;
  };

  struct [[nodiscard]] ActionParseResult {
    const ActionSpec* spec = nullptr; // Set for a recognized name even when its arguments are invalid.
    bool success = false;

    explicit operator bool() const { return success; }
  };

  // Evdev BTN_* code for a canonical mouse button name such as "MouseBack", or 0 when the name is not one. Matching is
  // case-insensitive.
  uint32_t mouseButtonFromName(std::string_view name);

  // Canonical name for an evdev BTN_* code, or nullptr for a button Umbriel does not name.
  const char* mouseButtonName(uint32_t button);

  // The BTN_* code binds store for a pressed button. Mice report their thumb buttons as either BTN_SIDE/BTN_EXTRA or
  // BTN_BACK/BTN_FORWARD; both pairs map to BTN_SIDE/BTN_EXTRA.
  uint32_t canonicalMouseButton(uint32_t button);

  // Parse a chord such as "Mod+Shift+h", "Ctrl+Alt+Delete", "Mod+WheelUp", "Mod+MouseBack", or "submap[resize],Escape".
  // Only the trigger fields are written; the action is set separately by parseAction. Returns false and leaves `output`
  // default-constructed on any malformed input.
  bool parseChord(std::string_view chord, Keybind& output);

  // Parse a config action string such as "window-close", "spawn foot -e htop", "window-set-primary-extent 0.5",
  // "workspace-switch --index 2 --output DP-1", or "workspace-switch 2", writing the action and its payload into
  // `output` without touching the trigger fields. Words split like a shell (see splitActionString). Both `spawn` and
  // `spawn-floating` keep the raw rest of the string as their command.
  ActionParseResult parseAction(std::string_view value, Keybind& output);

  // The same grammar over words that are already split, as `umbriel msg` receives them. `words[0]` is the action name;
  // a `spawn` command is the remaining words joined with spaces.
  ActionParseResult parseActionWords(std::span<const std::string> words, Keybind& output);

  // Splits a config action string into words: whitespace separates words outside quotes, '…' is literal, "…" honours
  // \" and \\, and a backslash outside quotes escapes the next character. Adjacent pieces join into one word.
  // An unterminated quote or trailing backslash returns false and leaves the completed words for diagnostics.
  [[nodiscard]] bool splitActionString(std::string_view text, std::vector<std::string>& words);

  // Argument values every action encoding shares, so the word grammar and the IPC action request accept the same set.
  std::optional<LayoutMode> layoutModeNamed(std::string_view name);
  std::string_view layoutModeName(LayoutMode mode);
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
  // The one table mapping an argument kind to the flags it accepts, so the parser and completion agree.
  inline constexpr std::string_view kActionFlagOutputWord = "--output";
  inline constexpr std::string_view kActionFlagWindowWord = "--window";
  inline constexpr std::string_view kActionFlagIndexWord = "--index";
  inline constexpr std::string_view kActionFlagCreateWord = "--create";
  inline constexpr std::string_view kActionFlagPullWord = "--pull";
  inline constexpr std::string_view kActionFlagAllWord = "--all";
  // Screenshot actions read these beside their option table.
  inline constexpr std::string_view kScreenshotPipeWord = "--pipe";
  inline constexpr std::string_view kScreenshotPickWord = "--pick";
  inline constexpr unsigned kActionFlagOutput = 1U << 0;
  inline constexpr unsigned kActionFlagWindow = 1U << 1;
  inline constexpr unsigned kActionFlagIndex = 1U << 2;
  inline constexpr unsigned kActionFlagCreate = 1U << 3;
  inline constexpr unsigned kActionFlagPull = 1U << 4;
  inline constexpr unsigned kActionFlagAll = 1U << 5;
  unsigned actionAllowedFlags(ActionArgKind kind);
  // The mask a flag word selects, or 0 when the word is no argument flag. The inverse of the words above.
  unsigned actionFlagMask(std::string_view word);
  bool actionFlagTakesValue(unsigned flagMask);
  bool validActionFraction(double fraction);
  // A signed, non-zero extent change of at most 0.9.
  bool validActionFractionDelta(double delta);
  bool validActionOpacity(double opacity);
  bool validActionOpacityDelta(double delta);
  // The span the config's `output.<name>.sdr_white` accepts.
  bool validSdrWhiteNits(double nits);

  // Named action roots only; suppression and current-pool cycle have no named reference.
  struct EffectActionReference {
    std::string_view name;
    EffectKind kind;
    bool poolRequired;
  };
  std::optional<EffectActionReference> effectActionReference(const Keybind& bind);
  // The slot an effect action selects into, or nullopt when the action is not an effect action. `Animation` is not a
  // slot, so no action ever names it.
  std::optional<EffectKind> effectSlotKind(KeybindAction action);

  std::span<const ActionSpec> actionSpecs();
  // The spec with exactly this name, or null.
  const ActionSpec* findActionSpec(std::string_view name);
  // The option a `--name` or `--no-name` word selects, or null. `on` is false for the latter.
  const ScreenshotOptionSpec* findScreenshotOption(std::string_view word, bool& on);
  // Whether a screenshot action takes this option beside the arguments already given.
  bool screenshotOptionAllowed(const ScreenshotOptionSpec& spec, KeybindAction action, const ScreenshotArg& arg);
  // Why these screenshot arguments cannot be used together, or null.
  const char* screenshotArgError(KeybindAction action, const ScreenshotArg& arg);
  // The arguments as action words, with a leading space.
  std::string screenshotArgText(const ScreenshotArg& arg);

  // The binds used when no config file supplies any.
  std::vector<Keybind> defaultKeybinds();

} // namespace umbriel
