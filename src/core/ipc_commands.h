#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  // Every request the IPC socket answers, in the order `umbriel --help` and completion list them.
  enum class IpcCommand : uint8_t {
    Lock,
    GlobalShortcuts,
    GlobalShortcutsConfigure,
    GlobalShortcutsRevoke,
    GlobalShortcutsEdit,
    InputCapturePermissions,
    InputCaptureRevoke,
    XwaylandSettings,
    WorkspaceActivate,
    OutputCreate,
    OutputDestroy,
    ConfigReplace,
    ConfigSet,
    ConfigGet,
    ConfigUnset,
    ConfigDump,
    Effects,
    Windows,
    FocusedWindow,
    Workspaces,
    Submap,
    Layers,
    Outputs,
    Color,
    Tearing,
    KeyboardLayouts,
    DwellClickState,
    Action,
    Actions,
    OutputPreview,
    OutputConfirm,
    OutputRevert,
    ConfigOverrides,
    ConfigSchema,
    ScreencastSession,
    Subscribe,
    EffectAudio,
    EffectUniforms,
#ifdef UMBRIEL_HARNESS
    Settle,
    ClockFreeze,
    ClockAdvance,
    ClockResume,
    SwipeTest,
    PinchTest,
    AnimationCaptureFail,
    BlurCompositeSplit,
    EventPacingHold,
    RendererRecover,
    PlaneCursor,
    OutputCommitFail,
    OutputFrameFail,
    OutputPreviewTimeout,
    ConfirmationFail,
    EffectFrames,
    CursorState,
#endif
  };

  // Who a command is for. The first four are the `umbriel --help` section that lists it.
  enum class IpcCommandGroup : uint8_t {
    Control,
    // Spelled `umbriel config <verb>` on the command line; the request names it `config-<verb>`.
    Config,
    Inspect,
    Harness,
    // Sent by programs, and by `umbriel msg` and `umbriel subscribe`. The name is not a command line word itself.
    Socket,
  };

  // What a request carries besides `cmd`.
  enum class IpcArguments : uint8_t {
    None,    // nothing; other fields are ignored
    Refused, // nothing; any other field is an error
    Words,   // `args`, one string per command line word
    Fields,  // typed fields of the command's own
  };

  // How the reply is sent, and what the connection becomes.
  enum class IpcExecution : uint8_t {
    Reply,        // answered as soon as the command has run
    DrawnReply,   // a successful reply waits for a frame on every enabled output
    SettledReply, // like DrawnReply, and for no pending layout or animation
    TrackedReply, // the command is undone when the client leaves without reading the reply
    Session,      // sets a state that lasts as long as the connection
    Stream,       // keeps the connection open for events
    Producer,     // keeps the connection open for live effect input, which a silent or departed client gives up
  };

  // The command runs to completion before its reply, whenever that is sent. The others live as long as a connection.
  constexpr bool ipcRunsToCompletion(IpcExecution execution) {
    switch (execution) {
    case IpcExecution::Reply:
    case IpcExecution::DrawnReply:
    case IpcExecution::SettledReply:
    case IpcExecution::TrackedReply:
      return true;
    case IpcExecution::Session:
    case IpcExecution::Stream:
    case IpcExecution::Producer:
      return false;
    }
    std::unreachable();
  }

  // What shell completion offers for a command's argument words; `None` offers only the JSON flags.
  struct IpcArgCompletion {
    enum class Kind : uint8_t {
      None,
      Path,   // the shell completes a filesystem path
      Output, // an output name, live or configured
      Choice, // one of `choices`
    };

    constexpr IpcArgCompletion() = default;
    constexpr IpcArgCompletion(
        Kind kind, std::span<const std::string_view> choices = {}, std::string_view description = {}
    )
        : kind(kind), choices(choices), description(description) {}

    Kind kind = Kind::None;
    std::span<const std::string_view> choices;
    std::string_view description;
  };

  struct IpcCommandSpec {
    IpcCommand command;
    std::string_view name;
    std::string_view argSpec = {}; // NOLINT(readability-redundant-member-init) supports designated initializers
    std::string_view description;
    IpcCommandGroup group;
    IpcArguments arguments = IpcArguments::None;
    IpcExecution execution = IpcExecution::Reply;
    // How long the CLI waits for the reply.
    int replyTimeoutSec = 2;
    IpcArgCompletion completion{IpcArgCompletion::Kind::None};
  };

  // The Config group's request names carry this prefix and the CLI spells them as two words.
  inline constexpr std::string_view kConfigCommandPrefix = "config-";
  // `config unset`'s argument that drops every override.
  inline constexpr std::string_view kUnsetAllWord = "--all";
  // `input-capture-revoke`'s argument that revokes every grant.
  inline constexpr std::string_view kRevokeAllWord = "all";

  inline constexpr std::array kIpcRevokeChoices{kRevokeAllWord};
  inline constexpr std::array kIpcUnsetChoices{kUnsetAllWord};
#ifdef UMBRIEL_HARNESS
  inline constexpr std::array kIpcOnOffChoices{std::string_view{"on"}, std::string_view{"off"}};
  inline constexpr std::array kIpcGesturePhaseChoices{
      std::string_view{"begin"}, std::string_view{"update"}, std::string_view{"end"}
  };
#endif

  inline constexpr IpcCommandSpec kIpcCommands[] = {
      {.command = IpcCommand::Lock,
       .name = "lock",
       .description = "request a session lock",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Refused},
      {.command = IpcCommand::GlobalShortcuts,
       .name = "global-shortcuts",
       .description = "inspect live and remembered application shortcuts",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::GlobalShortcutsConfigure,
       .name = "global-shortcuts-configure",
       .description = "open the application global shortcut editor",
       .group = IpcCommandGroup::Control},
      {.command = IpcCommand::GlobalShortcutsRevoke,
       .name = "global-shortcuts-revoke",
       .argSpec = "<application|all>",
       .description = "forget shortcut approval and close matching live sessions",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::GlobalShortcutsEdit,
       .name = "global-shortcuts-edit",
       .argSpec = "<application> <id> <chord> [<id> <chord> ...]",
       .description = "review changes to approved shortcuts",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::InputCapturePermissions,
       .name = "input-capture-permissions",
       .description = "list remembered input capture grants",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::InputCaptureRevoke,
       .name = "input-capture-revoke",
       .argSpec = "<id|all>",
       .description = "forget capture permission and stop sessions using it",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcRevokeChoices, "every remembered grant"}},
      {.command = IpcCommand::XwaylandSettings,
       .name = "xwayland-settings",
       .argSpec = "<font> <icon-theme>",
       .description = "announce a font and icon theme to X11 applications",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::WorkspaceActivate,
       .name = "workspace-activate",
       .argSpec = "<id> <output>",
       .description = "activate an existing workspace by ID on its output",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::OutputCreate,
       .name = "output-create",
       .argSpec = "<name> [mode]",
       .description = "create a virtual output (optional mode, as 1920x1080@60)",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::OutputDestroy,
       .name = "output-destroy",
       .argSpec = "<name>",
       .description = "destroy a virtual output",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Output}},
      {.command = IpcCommand::ConfigReplace,
       .name = "config-replace",
       .argSpec = "<path>",
       .description = "load and watch a different config file",
       .group = IpcCommandGroup::Control,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Path}},
      {.command = IpcCommand::ConfigSet,
       .name = "config-set",
       .argSpec = "<key> <value>",
       .description = "override a config value until the compositor exits",
       .group = IpcCommandGroup::Config,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::ConfigGet,
       .name = "config-get",
       .argSpec = "<key>",
       .description = "print the active value of a config key",
       .group = IpcCommandGroup::Config,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::ConfigUnset,
       .name = "config-unset",
       .argSpec = "<key|--all>",
       .description = "drop runtime overrides so the file or default applies again",
       .group = IpcCommandGroup::Config,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcUnsetChoices, "drop every override"}},
      {.command = IpcCommand::ConfigDump,
       .name = "config-dump",
       .description = "print resolved base, overrides and effective config",
       .group = IpcCommandGroup::Config},
      {.command = IpcCommand::Effects,
       .name = "effects",
       .description = "inspect effect presets, pools, and owner selections",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Windows,
       .name = "windows",
       .description = "list windows (app id and title)",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::FocusedWindow,
       .name = "focused-window",
       .description = "print the focused window (app id and title)",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Workspaces,
       .name = "workspaces",
       .description = "list workspaces and their layouts",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Submap,
       .name = "submap",
       .description = "show the active keybind submap",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Layers,
       .name = "layers",
       .description = "list layer-shell surfaces",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Outputs,
       .name = "outputs",
       .description = "list outputs and modes",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Color,
       .name = "color",
       .description = "show color-management state",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Tearing,
       .name = "tearing",
       .description = "show tearing-control state",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::KeyboardLayouts,
       .name = "keyboard-layouts",
       .description = "list keyboard layouts",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::DwellClickState,
       .name = "dwell-click-state",
       .description = "inspect dwell clicker state",
       .group = IpcCommandGroup::Inspect},
      {.command = IpcCommand::Action,
       .name = "action",
       .description = "run one action with typed arguments",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields},
      {.command = IpcCommand::Actions,
       .name = "actions",
       .description = "list every action with its arguments",
       .group = IpcCommandGroup::Socket},
      {.command = IpcCommand::OutputPreview,
       .name = "output-preview",
       .description = "apply output settings until they are confirmed, reverted, or expire",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields,
       .execution = IpcExecution::TrackedReply},
      {.command = IpcCommand::OutputConfirm,
       .name = "output-confirm",
       .description = "keep and save an output preview",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields},
      {.command = IpcCommand::OutputRevert,
       .name = "output-revert",
       .description = "undo an output preview",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields},
      {.command = IpcCommand::ConfigOverrides,
       .name = "config-overrides",
       .description = "set and unset persistent overrides in one step",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields},
      {.command = IpcCommand::ConfigSchema,
       .name = "config-schema",
       .description = "describe every config key this compositor accepts",
       .group = IpcCommandGroup::Socket},
      {.command = IpcCommand::ScreencastSession,
       .name = "screencast-session",
       .description = "report whether this client is casting the screen",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields,
       .execution = IpcExecution::Session},
      {.command = IpcCommand::Subscribe,
       .name = "subscribe",
       .description = "stream events as JSON lines",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields,
       .execution = IpcExecution::Stream},
      {.command = IpcCommand::EffectAudio,
       .name = "effect-audio",
       .description = "feed the audio spectrum to effects",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields,
       .execution = IpcExecution::Producer},
      {.command = IpcCommand::EffectUniforms,
       .name = "effect-uniforms",
       .description = "feed live uniforms to an output's screen effect",
       .group = IpcCommandGroup::Socket,
       .arguments = IpcArguments::Fields,
       .execution = IpcExecution::Producer},
#ifdef UMBRIEL_HARNESS
      {.command = IpcCommand::Settle,
       .name = "settle",
       .description = "wait until no layout or animation is pending and every output has drawn a frame",
       .group = IpcCommandGroup::Harness,
       .execution = IpcExecution::SettledReply,
       .replyTimeoutSec = 35},
      {.command = IpcCommand::ClockFreeze,
       .name = "clock-freeze",
       .description = "stop animation time",
       .group = IpcCommandGroup::Harness},
      {.command = IpcCommand::ClockAdvance,
       .name = "clock-advance",
       .argSpec = "<ms>",
       .description = "move frozen animation time forward and wait until every output has drawn it",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words,
       .execution = IpcExecution::DrawnReply,
       .replyTimeoutSec = 35},
      {.command = IpcCommand::ClockResume,
       .name = "clock-resume",
       .description = "let animation time follow the monotonic clock again, from where it stopped",
       .group = IpcCommandGroup::Harness},
      {.command = IpcCommand::SwipeTest,
       .name = "swipe-test",
       .argSpec = "<begin|update|end> <ms> [fingers|dx dy|cancelled]",
       .description = "inject touchpad swipe events (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcGesturePhaseChoices, "swipe phase"}},
      {.command = IpcCommand::PinchTest,
       .name = "pinch-test",
       .argSpec = "<begin|update|end> <ms> [fingers|scale|cancelled]",
       .description = "inject touchpad pinch events (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcGesturePhaseChoices, "pinch phase"}},
      {.command = IpcCommand::AnimationCaptureFail,
       .name = "animation-capture-fail",
       .argSpec = "<on|off>",
       .description = "inject animation capture failure (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcOnOffChoices, "state"}},
      {.command = IpcCommand::BlurCompositeSplit,
       .name = "blur-composite-split",
       .argSpec = "<on|off>",
       .description =
           "composite backdrop blur through an effect buffer and wait until every output has drawn it (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words,
       .execution = IpcExecution::DrawnReply,
       .replyTimeoutSec = 35,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcOnOffChoices, "state"}},
      {.command = IpcCommand::EventPacingHold,
       .name = "event-pacing-hold",
       .argSpec = "<on|off>",
       .description = "hold paced IPC events back until off (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcOnOffChoices, "state"}},
      {.command = IpcCommand::RendererRecover,
       .name = "renderer-recover",
       .description = "emit renderer loss and exercise recovery",
       .group = IpcCommandGroup::Harness},
      {.command = IpcCommand::PlaneCursor,
       .name = "plane-cursor",
       .argSpec = "<output> <x> <y> <visible> <image> [width height hotspot_x hotspot_y]",
       .description = "synthesize a hardware cursor plane sample (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::OutputCommitFail,
       .name = "output-commit-fail",
       .argSpec = "<output> <count>",
       .description = "refuse the next commits that configure an output (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::OutputFrameFail,
       .name = "output-frame-fail",
       .argSpec = "<output> <count>",
       .description = "fail the next frames of an output (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::OutputPreviewTimeout,
       .name = "output-preview-timeout",
       .argSpec = "<ms>",
       .description = "set how long output previews last (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words},
      {.command = IpcCommand::ConfirmationFail,
       .name = "confirmation-fail",
       .argSpec = "<on|off>",
       .description = "keep confirmation dialogs from being drawn (harness only)",
       .group = IpcCommandGroup::Harness,
       .arguments = IpcArguments::Words,
       .completion = {IpcArgCompletion::Kind::Choice, kIpcOnOffChoices, "state"}},
      {.command = IpcCommand::EffectFrames,
       .name = "effect-frames",
       .description = "count frames drawn for persistent effects per output",
       .group = IpcCommandGroup::Harness},
      {.command = IpcCommand::CursorState,
       .name = "cursor-state",
       .description = "inspect the current client cursor source (harness only)",
       .group = IpcCommandGroup::Harness},
#endif
  };

  consteval bool ipcCommandsMatchTheirEnum() {
    for (size_t index = 0; index < std::size(kIpcCommands); ++index) {
      if (std::to_underlying(kIpcCommands[index].command) != index) {
        return false;
      }
    }
#ifdef UMBRIEL_HARNESS
    return kIpcCommands[std::size(kIpcCommands) - 1].command == IpcCommand::CursorState;
#else
    return kIpcCommands[std::size(kIpcCommands) - 1].command == IpcCommand::EffectUniforms;
#endif
  }
  static_assert(ipcCommandsMatchTheirEnum(), "kIpcCommands describes every IpcCommand once, in enum order");

  constexpr const IpcCommandSpec& ipcCommandSpec(IpcCommand command) {
    return kIpcCommands[std::to_underlying(command)];
  }

  // The command a request's `cmd` names, or nullptr.
  const IpcCommandSpec* findIpcCommand(std::string_view name);
  // The command `umbriel <word>` runs, or nullptr. Config and Socket commands have no such word.
  const IpcCommandSpec* findCliCommand(std::string_view word);
  // The Config-group command `umbriel config <verb>` runs, or nullptr.
  const IpcCommandSpec* findConfigCommand(std::string_view verb);
  // How the command line spells a command: `config set` for `config-set`, the request name otherwise.
  std::string cliName(const IpcCommandSpec& spec);

  // Every family `subscribe` streams, in the order a subscriber gets their current state.
  enum class IpcEvent : uint8_t {
    Theme,
    Overview,
    KeyboardLayout,
    Windows,
    Workspaces,
    Submap,
    ScreenCast,
    Layers,
    Outputs,
    SessionLock,
  };

  inline constexpr std::array<std::string_view, 10> kIpcEventNames = {"theme",       "overview",   "keyboard_layout",
                                                                      "windows",     "workspaces", "submap",
                                                                      "screencast",  "layers",     "outputs",
                                                                      "session_lock"};
  static_assert(kIpcEventNames.size() == std::to_underlying(IpcEvent::SessionLock) + 1);

} // namespace umbriel
