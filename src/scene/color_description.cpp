#include "scene/color_description.h"

namespace umbriel {

  namespace {

    bool primariesEqual(const wlr_color_primaries& left, const wlr_color_primaries& right) {
      return left.red.x == right.red.x
          && left.red.y == right.red.y
          && left.green.x == right.green.x
          && left.green.y == right.green.y
          && left.blue.x == right.blue.x
          && left.blue.y == right.blue.y
          && left.white.x == right.white.x
          && left.white.y == right.white.y;
    }

    // A profile swap with identical colorimetry is still a description change
    // for the clients reading it through icc_file.
    bool iccProfilesEqual(const IccProfileStore& left, const IccProfileStore& right) {
      return left == right || (left != nullptr && right != nullptr && *left == *right);
    }

  } // namespace

  ColorLuminances defaultColorLuminances(uint32_t transferFunction) {
    switch (transferFunction) {
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ:
      return {.min = 0.005F, .max = 10000.0F, .reference = 203.0F};
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886:
      return {.min = 0.01F, .max = 100.0F, .reference = 100.0F};
    default:
      return {};
    }
  }

  bool colorDescriptionsEqual(const ColorDescription& left, const ColorDescription& right) {
    const auto& a = left.data;
    const auto& b = right.data;
    return a.tf_named == b.tf_named
        && left.tfPower == right.tfPower
        && a.primaries_named == b.primaries_named
        && (a.primaries_named != 0 || primariesEqual(left.customPrimaries, right.customPrimaries))
        && a.has_mastering_display_primaries == b.has_mastering_display_primaries
        && (!a.has_mastering_display_primaries
            || primariesEqual(a.mastering_display_primaries, b.mastering_display_primaries))
        && a.has_mastering_luminance == b.has_mastering_luminance
        && (!a.has_mastering_luminance
            || (a.mastering_luminance.min == b.mastering_luminance.min
                && a.mastering_luminance.max == b.mastering_luminance.max))
        && a.max_cll == b.max_cll
        && a.max_fall == b.max_fall
        && left.luminances.min == right.luminances.min
        && left.luminances.max == right.luminances.max
        && left.luminances.reference == right.luminances.reference
        && iccProfilesEqual(left.iccProfile, right.iccProfile)
        && left.decodeTransform == right.decodeTransform
        && left.iccOnly == right.iccOnly
        && left.luminanceMultiplier == right.luminanceMultiplier
        && left.customLuminances == right.customLuminances
        && left.absoluteLuminance == right.absoluteLuminance
        && left.requiresHdrOutput == right.requiresHdrOutput;
  }

  bool colorDescriptionRequestsHdrOutput(const ColorDescription& description) {
    // Clients can compose SDR into PQ using the advertised preferred encoding.
    // A declared SDR content peak must not trigger HDR just because of that
    // encoding. Keep HDR mastering metadata and unknown peaks eligible.
    return description.requiresHdrOutput
        && (description.data.max_cll == 0
            || static_cast<float>(description.data.max_cll) > description.luminances.reference
            || (description.data.has_mastering_luminance
                && description.data.mastering_luminance.max > description.luminances.reference));
  }

  wlr_color_transfer_function bufferTransferFunction(const ColorDescription& description) {
    // Deliberately not wlr_color_manager_v1_transfer_function_to_wlr: that
    // converter aborts on named values wlroots does not map (including the
    // deprecated-but-live WP_..._SRGB, which only maps through
    // compound_power_2_4) and untrusted client descriptions must never reach
    // an assert.
    switch (description.data.tf_named) {
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886:
      return WLR_COLOR_TRANSFER_FUNCTION_BT1886;
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22:
      return WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR:
      return WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ:
      return WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB:
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4:
      // The IEC 61966-2-1 curve under either protocol name.
      return WLR_COLOR_TRANSFER_FUNCTION_SRGB;
    default:
      break;
    }
    // An exponent or a sampled table decodes exactly through the scene's power
    // and LUT stages, which the caller sets alongside this value; a named
    // curve the setter cannot express stays unspecified (0).
    return static_cast<wlr_color_transfer_function>(0);
  }

} // namespace umbriel
