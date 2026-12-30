#pragma once

#include "wlr_color.h"

#include <cstdint>
#include <memory>
#include <vector>

extern "C" {
#include <wlr/types/wlr_color_management_v1.h>
}

namespace umbriel {

  // Refcounted transform ownership for one that outlives the object that built
  // it: a description handed to clients and held by a scene buffer meanwhile.
  using SharedColorTransform = std::shared_ptr<wlr_color_transform>;

  // Raw ICC bytes advertised by get_information's icc_file for a characterized
  // output. Shared because image descriptions snapshot the store: every
  // information request on the same description must return the exact same
  // data.
  using IccProfileStore = std::shared_ptr<const std::vector<uint8_t>>;

  struct ColorLuminances {
    float min = 0.2F;
    float max = 80.0F;
    float reference = 80.0F;
  };

  struct ColorDescription {
    wlr_image_description_v1_data data{};
    wlr_color_primaries customPrimaries{};
    // Output/preferred descriptions only: the EOTF exponent when the panel's
    // transfer is exactly a power with no named protocol value, reported as
    // the protocol's tf_power. Client-created descriptions never set it; the
    // renderer paints their curves through named transfer functions.
    float tfPower = 0.0F;
    // Raw ICC bytes get_information advertises via its icc_file event ("ICC
    // profile matching the image description"). Empty when the description has
    // no matching profile: inert or HDR/PQ descriptions. Output descriptions
    // carry the characterization's profile; client-created ICC descriptions
    // carry the client's exact bytes (color-management-v1.xml,
    // wp_image_description_info_v1: "if the image description contains an ICC
    // profile, it must send the icc_file event").
    IccProfileStore iccProfile;
    // Output/preferred descriptions only: the exact content decode for a
    // sampled panel curve, which neither a named curve nor tfPower states. The
    // renderer applies it to a surface tagged with this description, so the
    // advertised encoding and what it renders never disagree. Null when the
    // named curve or tfPower above is already exact.
    SharedColorTransform decodeTransform;
    // A configured display LUT is only representable by its ICC profile.
    bool iccOnly = false;
    ColorLuminances luminances;
    float luminanceMultiplier = 1.0F;
    bool customLuminances = false;
    bool absoluteLuminance = false;
    bool requiresHdrOutput = false;
  };

  ColorLuminances defaultColorLuminances(uint32_t transferFunction);
  bool colorDescriptionsEqual(const ColorDescription& left, const ColorDescription& right);

  // HDR encodings can carry SDR content. A known content peak at or below
  // reference white does not request an automatic display mode switch unless
  // the client also supplies HDR mastering luminance.
  bool colorDescriptionRequestsHdrOutput(const ColorDescription& description);

  // Buffer-side transfer function for a description. Named transfer functions
  // map directly; an exponent or sampled table the setter cannot express stays
  // unspecified (0), and the caller decodes it through the scene's power or LUT
  // stage so the advertised curve is never substituted.
  [[nodiscard]] wlr_color_transfer_function bufferTransferFunction(const ColorDescription& description);

} // namespace umbriel
