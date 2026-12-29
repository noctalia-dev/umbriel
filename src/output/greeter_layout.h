#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct wlr_output;
struct wlr_output_mode;

namespace umbriel {
  struct OutputIdentity;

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
  struct GreeterHead {
    const GreeterDisplay& display;
    wlr_output_mode* mode;

    bool matchesGeometry(const wlr_output& output, std::array<int, 2> position) const;
    bool deferFirstFrame(const wlr_output& output, std::array<int, 2> position) const;
  };
  std::optional<GreeterHead>
  matchGreeterHead(const GreeterLayout& layout, const OutputIdentity& identity, wlr_output* output);
  std::optional<GreeterLayout> parseGreeterLayout(std::string_view contents);
  std::optional<GreeterLayout> readGreeterLayout(const char* path);
} // namespace umbriel
