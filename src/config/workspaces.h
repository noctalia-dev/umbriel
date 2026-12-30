#pragma once

#include "config/layout.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

namespace umbriel {

  inline constexpr size_t kMaxWorkspaces = 64;

  struct WorkspaceIndex {
    size_t value = 0;
    bool operator==(const WorkspaceIndex&) const = default;
  };
  struct WorkspaceName {
    std::string value;
    bool operator==(const WorkspaceName&) const = default;
  };
  using WorkspaceReference = std::variant<WorkspaceIndex, WorkspaceName>;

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

  // Direction along which an output's workspaces are arranged. Scrolling layouts
  // always scroll perpendicular to it.
  enum class WorkspaceAxis {
    Vertical,
    Horizontal,
  };

  enum class CrossOutputSwitch : std::uint8_t {
    Focus,
    Pull,
  };

  struct WorkspacesConfig {
    // Re-selecting the active workspace jumps back to the previous one.
    bool backAndForth = false;
    bool emptyAbove = false;
    CrossOutputSwitch crossOutputSwitch = CrossOutputSwitch::Focus;
    // Skip unoccupied workspaces when switching to the next or previous workspace.
    bool skipEmpty = false;
    bool operator==(const WorkspacesConfig&) const = default;
  };

  enum class WorkspaceOrigin : std::uint8_t {
    Anonymous,
    Declared,
    RuntimeNamed,
    // The lowest free global number a "global" output takes when it has no workspace of its own; replaced by the
    // next workspace to arrive while still empty.
    Fallback,
  };

  // Rule parsed from a [[workspace]] entry. Exactly one of `name` or `index`
  // is set. A `name` entry declares or customizes a globally unique named
  // workspace; an `index` entry applies layout overrides to a 1-based position.
  struct WorkspaceConfig {
    std::string name;
    std::string output;       // output scope for `index` rules
    std::string homeOutput;   // optional home output for `name` rules
    std::optional<int> index; // optional 1-based position selector
    std::optional<bool> persistent;
    std::optional<int> order;
    std::optional<bool> blockCapture;
    WorkspaceLayoutOverrides layout;
    bool operator==(const WorkspaceConfig&) const = default;
  };

  // Canonical session-wide declaration for a named workspace, merged from
  // `[output.*] workspaces = [...]` and `[[workspace]]` name entries.
  struct DeclaredWorkspace {
    std::string name;
    std::string homeOutput; // empty = unhomed
    bool persistent = true;
    int order = 0;
    bool operator==(const DeclaredWorkspace&) const = default;
  };

  // How a live workspace came to exist and what keeps it: `order` and `homeOutput` only apply to named ones.
  struct WorkspaceDeclaration {
    WorkspaceOrigin origin = WorkspaceOrigin::Anonymous;
    bool persistent = false;
    std::string homeOutput; // empty = unhomed
    std::optional<int> order;
  };

  // The scratchpad Umbriel provides when the configuration defines none; a wordless scratchpad action addresses it
  // too.
  inline constexpr std::string_view kImplicitScratchpad = "default";

  // A user-defined scratchpad. An empty list means Umbriel provides the implicit scratchpad
  // `kImplicitScratchpad` instead.
  struct ScratchpadConfig {
    std::string name;
    std::string spawnWhenEmpty;
    bool hideWhenEmpty = false;
    bool proportionalSize = false;
    // A shown pad holds its output's pointer and keyboard, and leaves when a window behind it would get them.
    bool modal = true;
    // A shown pad stays up when its output switches workspace.
    bool sticky = false;
    // Launches made while the pad is shown join it.
    bool captureLaunches = true;
    // Layout overrides as in [[workspace]]. Without `mode` the pad uses stacking, not the global [layout] mode.
    WorkspaceLayoutOverrides layout{};
    bool operator==(const ScratchpadConfig&) const = default;
  };

  // Resolved workspace entry for a specific output. Anonymous entries use
  // their current one-based position as the protocol label; `named` keeps an
  // explicit configured name stable across inventory reconciliation.
  struct ResolvedWorkspace {
    std::string name;
    bool named = false;
    ResolvedLayoutConfig layout;
    bool operator==(const ResolvedWorkspace&) const = default;
  };

  struct ResolvedWorkspaceSet {
    bool dynamic = false;
    bool global = false;
    size_t omittedNamed = 0;
    std::vector<ResolvedWorkspace> workspaces;
    bool operator==(const ResolvedWorkspaceSet&) const = default;
  };

} // namespace umbriel
