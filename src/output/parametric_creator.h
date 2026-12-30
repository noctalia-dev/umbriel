#pragma once

#include <cstdint>
#include <vector>
#include <wayland-server-core.h>

struct wlr_renderer;

namespace umbriel {

  class ImageDescriptions;

  // The named encodings the renderer can paint, as protocol values.
  struct SupportedColors {
    std::vector<uint32_t> transferFunctions;
    std::vector<uint32_t> primaries;

    static SupportedColors fromRenderer(wlr_renderer* renderer);
  };

  // Answers create_parametric_creator. Both references outlive every client.
  void createParametricCreator(
      wl_resource* managerResource, uint32_t id, ImageDescriptions& descriptions, const SupportedColors& supported
  );

} // namespace umbriel
