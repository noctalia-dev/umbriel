#pragma once

// How color descriptions are formed for wp_color_management clients and read from their requests.

#include "output/colorimetry.h"
#include "scene/color_description.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

struct wlr_output_image_description;

namespace umbriel {

  // Translate the piecewise sRGB curve at the negotiated protocol boundary.
  uint32_t colorTransferFunctionToWire(uint32_t transferFunction, uint32_t version);
  uint32_t colorTransferFunctionFromWire(uint32_t transferFunction, uint32_t version);

  // Automatic HDR offers a PQ encoding before scanout switches. Its target
  // volume still describes the current output, independently of that encoding.
  ColorDescription outputColorDescription(
      const wlr_output_image_description* outputDescription, float effectiveSdrWhite, bool automaticHdrAvailable = false
  );

  // Characterized-panel override for the output description of a panel that a
  // staged SDR gamut mapping writes into: its custom primaries, its transfer
  // curve (named when one matches exactly, tf_power when it is a power, and a
  // decode table otherwise; the ICC file carries the curve exactly in every
  // case), and the profile get_information advertises through icc_file.
  // Callers pass the panel only when that mapping is staged; without one the
  // renderer composes into sRGB and the description must keep saying so. A
  // null panel changes nothing, and HDR (PQ) descriptions keep their BT.2020
  // encoding contract untouched.
  [[nodiscard]] ColorDescription characterizedOutputDescription(
      ColorDescription description, const PanelColorimetry* panel, IccProfileStore iccProfile,
      SharedColorTransform decodeTransform = {}
  );

  // Client-provided ICC descriptions
  // (wp_image_description_creator_icc_v1.set_icc_file). The profile must be ICC
  // v2/v4, 3-channel, of Display or ColorSpace class, matrix-shaper only, and
  // at most 32 MB; anything else is rejected here and delivered as
  // wp_image_description_v1.failed ('unsupported') by the caller, never a
  // protocol error. On success the description carries the client's exact
  // bytes in iccProfile plus the colorimetry the renderer can express:
  // custom primaries from the colorants and one of the exactly representable
  // transfer curves (linear, sRGB, gamma 2.2). Any other TRC is refused rather
  // than approximated by a different named curve.
  struct ClientIccDescription {
    std::optional<ColorDescription> description;
    // Rejection reason, empty on success.
    std::string error;
  };
  // set_icc_file's size limit (color-management-v1.xml: "The maximum size of
  // the ICC profile is 32 MB").
  inline constexpr size_t kClientIccSizeLimit = 32ULL * 1024ULL * 1024ULL;
  [[nodiscard]] ClientIccDescription
  clientIccDescription(std::span<const uint8_t> iccBytes, IccPayloadRelease release = {});

  // The named transfer function whose curve is exactly the power curve for
  // `exponent`, or 0. The renderer paints client content through named curves
  // only (wlr_scene_buffer_set_transfer_function takes no exponent), so only
  // ext_linear (1.0) and gamma 2.2 are exact: BT.1886 carries the BT.2035
  // luminance offset and is not a plain power, and every other exponent has no
  // named equivalent at all.
  [[nodiscard]] uint32_t namedTransferForPower(float exponent);

  // True when get_information can describe the description with parametric
  // events: color-management-v1.xml requires at least one of tf_power and
  // tf_named for a parametric description. A sampled panel curve that is not a
  // power has neither, so only the ICC profile states it; the parametric
  // request is answered with the compositor's sRGB working encoding instead.
  [[nodiscard]] bool parametricDescription(const ColorDescription& description);

  // Whether the renderer can invert custom primaries. A client's must pass before a description reaches it.
  bool renderablePrimaries(const wlr_color_primaries& primaries);

} // namespace umbriel
