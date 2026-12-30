#pragma once

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>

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

} // namespace umbriel
