#pragma once

#include <cstdint>
#include <string>

namespace umbriel {

  enum class RegionModifier : uint32_t { None, Super, Ctrl, Alt, Shift, Space };

  struct ScreenshotConfig {
    bool freezeScreen = true;
    bool confirmRegion = true;
    RegionModifier regionModifier = RegionModifier::None;
    float regionBorderWidth = 2.0F;
    float regionDimOpacity = 0.52F;
    bool showRegionHint = true;
    bool showRegionDimensions = true;
    std::string path = "~/Pictures/Screenshots/%Y-%m-%d_%H-%M-%S.png";
    bool copyToClipboard = true;
    bool saveToFile = true;
    bool operator==(const ScreenshotConfig&) const = default;
  };

  struct ScreenCastConfig {
    // Allow target-changing actions immediately. By default, the first such
    // action during a share requires explicit confirmation.
    bool disableDynamicConfirmation = false;
    bool operator==(const ScreenCastConfig&) const = default;
  };

} // namespace umbriel
