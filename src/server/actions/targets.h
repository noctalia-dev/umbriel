#pragma once

#include "config/keybind.h"
#include "focus/desktop.h"
#include "wlr.h"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

struct wlr_cursor;

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class FocusManager;
  class View;
  class Workspace;

  // What an action or an IPC request acts on: the window, workspace, output or scratchpad its arguments name, or the
  // one it means when they name none. Failures carry the message for the caller. Only workspaceToShow() changes
  // anything.
  class ActionTargets {
  public:
    ActionTargets(Desktop desktop, const FocusManager& focus, const DesktopOutputs& outputs, const wlr_cursor& pointer)
        : m_desktop(desktop), m_focus(focus), m_outputs(outputs), m_pointer(pointer) {}

    ActionTargets(const ActionTargets&) = delete;
    ActionTargets& operator=(const ActionTargets&) = delete;

    // Which focused window a window action addresses when it names none.
    enum class FocusSource : uint8_t {
      Seat,       // the keyboard focus, else the active workspace's focused window
      Scratchpad, // the keyboard focus while it is a scratchpad window, else none
      Workspace,  // the active workspace's focused window, whatever holds the keyboard
      Layout,     // the focused window of workspace(): the scratchpad's while one holds the keyboard
      Recent,     // the most recently focused mapped window on any active workspace
    };
    // The window whose place an action changes when it names none, or null. An attached dialog's place is its parent's,
    // so an action aimed at it acts on the window it lives in.
    View* focusedPlacement(FocusSource source = FocusSource::Seat) const;
    // The same for a window named by `id`, or focusedPlacement() when `id` is empty. Never null.
    [[nodiscard]] std::expected<View*, std::string> placement(std::string_view id) const;
    // The window an action addresses itself, not its place: its client (close, kill, screencast) or its own effects.
    // Null when `id` is empty and nothing is focused.
    [[nodiscard]] std::expected<View*, std::string> client(std::string_view id) const;

    // The workspace layout-relative window actions address: the keyboard-focused window's, so a keybind acts on the
    // window wearing the focus ring even when the pointer rests on another output. Else pointerWorkspace().
    Workspace* workspace() const;
    // The scratchpad holding the seat (its focused window's, or the empty one open on the pointer output), else the
    // pointer output's active workspace. Wheel binds and explicit workspace actions follow the pointer output.
    Workspace* pointerWorkspace() const;
    Workspace* focusWorkspace(const Keybind& bind) const;

    // Names resolve globally across the session; positions count from 1 on an output. Pure: names no output shows are
    // refused.
    [[nodiscard]] std::expected<Workspace*, std::string> shownWorkspace(const WorkspaceArg& selector) const;
    // Also finds a named workspace parked while no output can host it.
    [[nodiscard]] std::expected<Workspace*, std::string> anyWorkspace(const WorkspaceArg& selector) const;
    // Creates a declared workspace, or an undeclared one the selector allows, and attaches a parked one.
    [[nodiscard]] std::expected<Workspace*, std::string> workspaceToShow(const WorkspaceArg& selector);
    // The workspace with exactly this id on exactly this connector, or null.
    Workspace* workspaceById(std::string_view id, std::string_view connector) const;

    // The output workspace() sits on, else the pointer output.
    DesktopOutput* output() const;
    // Every output `name` matches, or all of them when it is empty. Includes disabled ones, which keep their state.
    std::vector<DesktopOutput*> outputsNamed(std::string_view name) const;
    // The one output `name` means, or the pointer output when it is empty. Includes disabled ones.
    [[nodiscard]] std::expected<DesktopOutput*, std::string> outputOrFocused(std::string_view name) const;
    // Includes disabled outputs, and refuses a descriptor several outputs share.
    [[nodiscard]] std::expected<DesktopOutput*, std::string> uniqueOutput(std::string_view name) const;
    // The nearest output beside `reference`. No wrap-around.
    [[nodiscard]] std::expected<DesktopOutput*, std::string>
    outputTowards(wlr_direction direction, DesktopOutput* reference) const;
    // The output `step` places away from `reference` in layout order, wrapping at both ends.
    [[nodiscard]] std::expected<DesktopOutput*, std::string> outputAfter(int step, DesktopOutput* reference) const;

    [[nodiscard]] std::expected<std::string_view, std::string> scratchpad(const Keybind& bind) const;

  private:
    [[nodiscard]] std::expected<View*, std::string> window(std::string_view id) const;
    [[nodiscard]] std::expected<Workspace*, std::string> workspaceAt(const WorkspaceArg& selector) const;

    Desktop m_desktop;
    const FocusManager& m_focus;
    const DesktopOutputs& m_outputs;
    const wlr_cursor& m_pointer;
  };

} // namespace umbriel
