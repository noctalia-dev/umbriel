#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {
  struct GreeterDisplay {
    std::string name;
    std::string monitor;
    bool enabled = false;
    int x = 0, y = 0;
    int width = 0, height = 0, refresh = 0;
    double scale = 1;
    int transform = 0;
  };

  using GreeterLayout = std::vector<GreeterDisplay>;
  std::optional<GreeterLayout> parseGreeterLayout(std::string_view contents);
  std::optional<GreeterLayout> readGreeterLayout(const char* path);
} // namespace umbriel
