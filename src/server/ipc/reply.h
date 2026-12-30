#pragma once

#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <utility>

namespace umbriel {

  // A request's `args` array, one string per CLI word.
  using IpcArgs = std::span<const std::string>;

  // Every reply is one of these two objects.
  inline nlohmann::json ipcOk(nlohmann::json value = nullptr) {
    return nlohmann::json::object({{"ok", std::move(value)}});
  }
  inline nlohmann::json ipcError(std::string message) { return nlohmann::json::object({{"err", std::move(message)}}); }

} // namespace umbriel
