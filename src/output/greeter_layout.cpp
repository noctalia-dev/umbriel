#include "output/greeter_layout.h"

#include "config/section.h"
#include "core/output_identity.h"
#include "output/mode_selection.h"
#include "wlr_color.h"

#include <algorithm>
#include <cmath>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include <wlr/types/wlr_output.h>
}

namespace umbriel {
  std::optional<GreeterHead>
  matchGreeterHead(const GreeterLayout& layout, const OutputIdentity& identity, wlr_output* output) {
    const auto saved = std::ranges::find(layout, identity.connector, &GreeterDisplay::name);
    const bool identified = !identity.make.empty() || !identity.model.empty() || !identity.serial.empty();
    if (saved == layout.end() || saved->monitor != (identified ? outputDescriptor(identity) : "")) {
      return {};
    }
    wlr_output_mode* mode = nullptr;
    if (saved->enabled) {
      mode = selectOutputMode(output, {.width = saved->width, .height = saved->height, .refreshMHz = saved->refresh});
      if (!mode || mode->refresh != saved->refresh) {
        return {};
      }
    }
    return GreeterHead{*saved, mode};
  }

  bool GreeterHead::matchesGeometry(const wlr_output& output, std::array<int, 2> position) const {
    return liveModeMatches(output, mode)
        && output.transform == static_cast<wl_output_transform>(display.transform)
        && output.scale == static_cast<float>(display.scale)
        && position[0] == display.x
        && position[1] == display.y;
  }

  bool GreeterHead::deferFirstFrame(const wlr_output& output, std::array<int, 2> position) const {
    // Keep an already lit connector on its boot buffer until the whole saved layout is validated.
    return output.enabled
        && output.current_mode
        && output.width > 0
        && output.height > 0
        && (!display.enabled || !matchesGeometry(output, position));
  }

  std::optional<GreeterLayout> parseGreeterLayout(std::string_view contents) {
    toml::table root;
    try {
      root = toml::parse(contents);
    } catch (const toml::parse_error&) {
      return {};
    }
    const auto* displays = root["display"].as_array();
    if (root.size() != 1 || !displays || displays->empty() || displays->size() > 32) {
      return {};
    }
    GreeterLayout result;
    std::vector<ConfigDiagnostic> diagnostics;
    for (const auto& entry : *displays) {
      const auto* table = entry.as_table();
      if (!table || table->size() != 10) {
        return {};
      }
      GreeterDisplay display;
      Section fields(*table, "display", diagnostics);
      fields.text("name", display.name)
          .text("monitor", display.monitor)
          .boolean("enabled", display.enabled)
          .integer("width", 0, 32768, display.width)
          .integer("height", 0, 32768, display.height)
          .integer("refresh_mhz", 0, 2000000, display.refresh)
          .integer("x", -65536, 65536, display.x)
          .integer("y", -65536, 65536, display.y)
          .real("scale", 0.25, 4.0, display.scale)
          .integer("transform", 0, 7, display.transform);
      if (!fields.allKeysKnown()
          || !diagnostics.empty()
          || !std::isfinite(display.scale)
          || display.name.empty()
          || display.name.size() > 256
          || display.monitor.size() > 512
          || std::ranges::contains(result, display.name, &GreeterDisplay::name)
          || (display.enabled && (display.width < 1 || display.height < 1 || display.refresh < 1))) {
        return {};
      }
      result.push_back(std::move(display));
    }
    if (std::ranges::none_of(result, &GreeterDisplay::enabled)) {
      return {};
    }
    return result;
  }

  std::optional<GreeterLayout> readGreeterLayout(const char* path) {
    if (!path || path[0] != '/') {
      return {};
    }
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
      return {};
    }
    struct stat info{};
    std::string contents;
    if (fstat(fd, &info) == 0
        && S_ISREG(info.st_mode)
        && info.st_uid == 0
        && (info.st_mode & 0022) == 0
        && info.st_size > 0
        && info.st_size <= 65536) {
      contents.resize(static_cast<size_t>(info.st_size));
      if (read(fd, contents.data(), contents.size()) != info.st_size) {
        contents.clear();
      }
    }
    close(fd);
    return parseGreeterLayout(contents);
  }
} // namespace umbriel
