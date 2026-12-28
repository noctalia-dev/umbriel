#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace umbriel {

  enum class ColorFormat; // config/config.h

  // A DRM connector as the master fd sees it: identity enough to match an
  // umbriel output name without holding the connector object.
  struct DrmConnectorInfo {
    uint32_t id;
    uint32_t type;   // DRM_MODE_CONNECTOR_*
    uint32_t typeId; // connector_type_id, the number a connector name ends in
  };

  // A connector-style output name ("HDMI-A-1") split into its type prefix and
  // trailing number. The suffix is nullopt when the name does not end in
  // "-<digits>".
  struct ConnectorNameParts {
    std::string_view prefix;
    std::optional<int> suffix;
  };

  ConnectorNameParts parseConnectorName(std::string_view name);

  // Lowercase with spaces, colons and dashes dropped, so a kernel enum name
  // ("YUV 4:4:4") compares equal to an umbriel spelling ("yuv444").
  std::string normalizeColorFormatName(std::string_view name);

  // The connector an output name refers to, or nullopt when the name matches
  // none, or matches more than one connector ambiguously. A name's trailing
  // number selects the connector whose type id equals it; a name without one
  // matches a connector type only when that type is unique on the device.
  std::optional<uint32_t> matchConnectorId(std::string_view outputName, std::span<const DrmConnectorInfo> connectors);

  // Sets and reads the kernel's "color format" connector property (kernel
  // 7.3+, pushed by amdgpu) for one output. Every failure is non-fatal and
  // comes back as a human-readable reason while the property stays at its
  // driver default. Resolution is cached per (fd, connector name).
  class ColorFormatProperty {
  public:
    // Set the property to `format`. Returns an empty string on success and a
    // reason otherwise. ColorFormat::Auto writes the kernel AUTO enum value
    // when the property exposes one.
    std::string apply(int drmFd, std::string_view connectorName, ColorFormat format);

    // Read back the live property value, or nullopt when the property is
    // unavailable or holds a value umbriel does not know.
    std::optional<ColorFormat> active(int drmFd, std::string_view connectorName) const;

  private:
    struct Resolution {
      int fd = -1;
      std::string name;
      bool valid = false;
      uint32_t connectorId = 0;
      uint32_t propertyId = 0;
      std::string reason; // resolution failure, empty when valid
      // Kernel enum value per umbriel choice, when the property exposes it.
      // Indexed by static_cast<size_t>(ColorFormat).
      std::optional<uint64_t> values[5];
    };

    // Resolve `connectorName` on `drmFd`, re-resolving when either changed.
    const Resolution& resolve(int drmFd, std::string_view connectorName) const;

    mutable Resolution m_resolution;
  };

} // namespace umbriel