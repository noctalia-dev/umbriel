#include "output/color_format.h"

#include "config/config.h"

#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <drm_mode.h>
#include <format>
#include <string>
#include <utility>
#include <vector>
#include <xf86drmMode.h>

namespace umbriel {
  namespace {
    // The kernel's connector property name, as the driver spells it.
    constexpr std::string_view kColorFormatProperty = "color format";

    // ColorFormat::Auto through ColorFormat::Yuv420.
    constexpr size_t kColorFormatCount = 5;

    // Canonical connector names as drivers spell them in sysfs
    // (/sys/class/drm/<card>-<name>-<id>), keyed by DRM connector type.
    constexpr std::pair<uint32_t, std::string_view> kConnectorTypeNames[] = {
        {DRM_MODE_CONNECTOR_VGA, "VGA"},
        {DRM_MODE_CONNECTOR_DVII, "DVI-I"},
        {DRM_MODE_CONNECTOR_DVID, "DVI-D"},
        {DRM_MODE_CONNECTOR_DVIA, "DVI-A"},
        {DRM_MODE_CONNECTOR_Composite, "Composite"},
        {DRM_MODE_CONNECTOR_SVIDEO, "S-VIDEO"},
        {DRM_MODE_CONNECTOR_LVDS, "LVDS"},
        {DRM_MODE_CONNECTOR_Component, "Component"},
        {DRM_MODE_CONNECTOR_9PinDIN, "9-pin DIN"},
        {DRM_MODE_CONNECTOR_DisplayPort, "DP"},
        {DRM_MODE_CONNECTOR_HDMIA, "HDMI-A"},
        {DRM_MODE_CONNECTOR_HDMIB, "HDMI-B"},
        {DRM_MODE_CONNECTOR_TV, "TV"},
        {DRM_MODE_CONNECTOR_eDP, "eDP"},
        {DRM_MODE_CONNECTOR_VIRTUAL, "VIRTUAL"},
        {DRM_MODE_CONNECTOR_DSI, "DSI"},
        {DRM_MODE_CONNECTOR_DPI, "DPI"},
        {DRM_MODE_CONNECTOR_WRITEBACK, "WRITEBACK"},
        {DRM_MODE_CONNECTOR_SPI, "SPI"},
        {DRM_MODE_CONNECTOR_USB, "USB"},
    };

    bool equalsIgnoreCase(std::string_view lhs, std::string_view rhs) {
      if (lhs.size() != rhs.size()) {
        return false;
      }
      for (size_t i = 0; i < lhs.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(lhs[i])) != std::tolower(static_cast<unsigned char>(rhs[i]))) {
          return false;
        }
      }
      return true;
    }

    std::optional<uint32_t> connectorTypeForName(std::string_view prefix) {
      for (const auto& [type, name] : kConnectorTypeNames) {
        if (equalsIgnoreCase(prefix, name)) {
          return type;
        }
      }
      return std::nullopt;
    }
  } // namespace

  ConnectorNameParts parseConnectorName(std::string_view name) {
    const auto dash = name.rfind('-');
    if (dash == std::string_view::npos || dash + 1 == name.size()) {
      return {name, std::nullopt};
    }
    const auto suffix = name.substr(dash + 1);
    int number = 0;
    const auto [ptr, ec] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), number);
    if (ec != std::errc{} || ptr != suffix.data() + suffix.size()) {
      return {name, std::nullopt};
    }
    return {name.substr(0, dash), number};
  }

  std::string normalizeColorFormatName(std::string_view name) {
    std::string normalized;
    normalized.reserve(name.size());
    for (const char c : name) {
      if (c == ' ' || c == ':' || c == '-') {
        continue;
      }
      normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return normalized;
  }

  std::optional<uint32_t> matchConnectorId(std::string_view outputName, std::span<const DrmConnectorInfo> connectors) {
    const ConnectorNameParts parts = parseConnectorName(outputName);
    const std::optional<uint32_t> prefixType = connectorTypeForName(parts.prefix);
    std::optional<uint32_t> match;
    size_t matches = 0;
    for (const auto& connector : connectors) {
      if (prefixType && connector.type != *prefixType) {
        continue;
      }
      if (parts.suffix && connector.typeId != static_cast<uint32_t>(*parts.suffix)) {
        continue;
      }
      match = connector.id;
      if (++matches > 1) {
        return std::nullopt; // The name does not single out one connector.
      }
    }
    return matches == 1 ? match : std::nullopt;
  }

  const ColorFormatProperty::Resolution& ColorFormatProperty::resolve(int drmFd, std::string_view connectorName) const {
    if (m_resolution.fd == drmFd && m_resolution.name == std::string(connectorName)) {
      return m_resolution;
    }
    m_resolution = Resolution{};
    m_resolution.fd = drmFd;
    m_resolution.name = std::string(connectorName);
    if (drmFd < 0) {
      m_resolution.reason = "not a DRM output";
      return m_resolution;
    }
    drmModeRes* resources = drmModeGetResources(drmFd);
    if (resources == nullptr) {
      m_resolution.reason = std::format("could not enumerate DRM resources: {}", std::strerror(errno));
      return m_resolution;
    }
    std::vector<DrmConnectorInfo> connectors;
    connectors.reserve(static_cast<size_t>(resources->count_connectors));
    for (int i = 0; i < resources->count_connectors; ++i) {
      drmModeConnector* connector = drmModeGetConnector(drmFd, resources->connectors[i]);
      if (connector == nullptr) {
        continue;
      }
      connectors.push_back({connector->connector_id, connector->connector_type, connector->connector_type_id});
      drmModeFreeConnector(connector);
    }
    drmModeFreeResources(resources);
    const std::optional<uint32_t> connectorId = matchConnectorId(connectorName, connectors);
    if (!connectorId) {
      m_resolution.reason = "no DRM connector matches the output name";
      return m_resolution;
    }
    m_resolution.connectorId = *connectorId;
    drmModeObjectProperties* properties = drmModeObjectGetProperties(drmFd, *connectorId, DRM_MODE_OBJECT_CONNECTOR);
    if (properties == nullptr) {
      m_resolution.reason = std::format("could not read connector properties: {}", std::strerror(errno));
      return m_resolution;
    }
    bool found = false;
    for (uint32_t i = 0; i < properties->count_props; ++i) {
      drmModePropertyPtr property = drmModeGetProperty(drmFd, properties->props[i]);
      if (property == nullptr) {
        continue;
      }
      found = std::string_view(property->name) == kColorFormatProperty;
      if (found) {
        m_resolution.propertyId = properties->props[i];
        for (int e = 0; e < property->count_enums; ++e) {
          const std::string normalized = normalizeColorFormatName(property->enums[e].name);
          for (size_t format = 0; format < kColorFormatCount; ++format) {
            if (normalizeColorFormatName(colorFormatName(static_cast<ColorFormat>(format))) == normalized) {
              m_resolution.values[format] = property->enums[e].value;
            }
          }
        }
      }
      drmModeFreeProperty(property);
      if (found) {
        break;
      }
    }
    drmModeFreeObjectProperties(properties);
    if (found) {
      m_resolution.valid = true;
    } else {
      m_resolution.connectorId = 0;
      m_resolution.reason = "connector does not expose the 'color format' property";
    }
    return m_resolution;
  }

  std::string ColorFormatProperty::apply(int drmFd, std::string_view connectorName, ColorFormat format) {
    const Resolution& resolution = resolve(drmFd, connectorName);
    if (!resolution.valid) {
      return resolution.reason;
    }
    const std::optional<uint64_t> value = resolution.values[static_cast<size_t>(format)];
    if (!value) {
      return std::format("kernel 'color format' does not expose '{}'", colorFormatName(format));
    }
    errno = 0;
    if (drmModeObjectSetProperty(
            drmFd, resolution.connectorId, DRM_MODE_OBJECT_CONNECTOR, resolution.propertyId, *value
        )
        != 0) {
      return std::format("driver rejected '{}': {}", colorFormatName(format), std::strerror(errno != 0 ? errno : EIO));
    }
    return {};
  }

  std::optional<ColorFormat> ColorFormatProperty::active(int drmFd, std::string_view connectorName) const {
    const Resolution& resolution = resolve(drmFd, connectorName);
    if (!resolution.valid) {
      return std::nullopt;
    }
    drmModeObjectProperties* properties =
        drmModeObjectGetProperties(drmFd, resolution.connectorId, DRM_MODE_OBJECT_CONNECTOR);
    if (properties == nullptr) {
      return std::nullopt;
    }
    std::optional<ColorFormat> result;
    for (uint32_t i = 0; i < properties->count_props; ++i) {
      if (properties->props[i] != resolution.propertyId) {
        continue;
      }
      for (size_t format = 0; format < kColorFormatCount; ++format) {
        if (resolution.values[format] && *resolution.values[format] == properties->prop_values[i]) {
          result = static_cast<ColorFormat>(format);
          break;
        }
      }
      break;
    }
    drmModeFreeObjectProperties(properties);
    return result;
  }

} // namespace umbriel