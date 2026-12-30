#pragma once

#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>

struct wlr_renderer;
struct wlr_surface;
struct wlr_tearing_control_manager_v1;

namespace umbriel {

  class OutputTopology;
  class View;
  struct ColorDescription;

  // The description a window's pixels are shown with, or null.
  using SurfaceDescriptionFn = std::function<const ColorDescription*(wlr_surface* root)>;

  // How each output and window is put on screen: the `color` and `tearing` commands.

  nlohmann::json colorReport(
      const OutputTopology& topology, std::span<const std::unique_ptr<View>> views, bool colorManagement,
      const wlr_renderer& renderer, const SurfaceDescriptionFn& surfaceDescription
  );
  nlohmann::json tearingReport(
      const OutputTopology& topology, std::span<const std::unique_ptr<View>> views,
      const wlr_tearing_control_manager_v1* protocol, const std::function<bool(wlr_surface*)>& asyncHint
  );

  // The named protocol curve, a power exponent for an output description's tf_power, "unspecified" for a description
  // without a curve, and "none" for no description at all.
  std::string surfaceTransferLabel(const ColorDescription* description);

} // namespace umbriel
