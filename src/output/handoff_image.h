#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace umbriel {
  struct HandoffImage {
    int width = 0;
    int height = 0;
    const void* pixels = nullptr;
  };

  // Each record contains a connector and native XRGB8888 pixels. The unnamed
  // record supplies a default for outputs without an exact match.
  inline HandoffImage handoffImage(std::span<const std::byte> bytes, std::string_view connector) {
    struct Header {
      char name[64];
      uint32_t width, height;
    };
    HandoffImage selected, fallback;
    while (!bytes.empty()) {
      if (bytes.size() < sizeof(Header)) {
        return {};
      }
      Header entry{};
      std::memcpy(&entry, bytes.data(), sizeof(entry));
      bytes = bytes.subspan(sizeof(entry));
      if (entry.name[63] || !entry.width || !entry.height || entry.width > 16384 || entry.height > 16384) {
        return {};
      }
      const auto size = static_cast<std::size_t>(entry.width) * entry.height * 4;
      if (size > bytes.size()) {
        return {};
      }
      const HandoffImage frame{static_cast<int>(entry.width), static_cast<int>(entry.height), bytes.data()};
      if (connector == entry.name) {
        selected = frame;
      } else if (!entry.name[0]) {
        fallback = frame;
      }
      bytes = bytes.subspan(size);
    }
    return selected.pixels ? selected : fallback;
  }
} // namespace umbriel
