#include "output/protocol_color_description.h"

#include <array>
#include <cmath>
#include <utility>

extern "C" {
#include <wlr/types/wlr_output.h>
}

namespace umbriel {

  namespace {

    bool primariesSet(const wlr_color_primaries& primaries) {
      return primaries.red.x != 0.0F
          || primaries.red.y != 0.0F
          || primaries.green.x != 0.0F
          || primaries.green.y != 0.0F
          || primaries.blue.x != 0.0F
          || primaries.blue.y != 0.0F
          || primaries.white.x != 0.0F
          || primaries.white.y != 0.0F;
    }

  } // namespace

  uint32_t colorTransferFunctionToWire(uint32_t transferFunction, uint32_t version) {
    const bool legacy = version < WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4_SINCE_VERSION;
    // compound_power_2_4 is the v2 name of the IEC 61966-2-1 encoding, and
    // srgb is deprecated from v2 (color-management-v1.xml transfer_function),
    // so the encoding is described by one name per version.
    if (legacy && transferFunction == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4) {
      return WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB;
    }
    if (!legacy && transferFunction == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB) {
      return WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4;
    }
    return transferFunction;
  }

  uint32_t colorTransferFunctionFromWire(uint32_t transferFunction, uint32_t version) {
    if (version < WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4_SINCE_VERSION
        && transferFunction == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB) {
      return WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4;
    }
    return transferFunction;
  }

  ColorDescription outputColorDescription(
      const wlr_output_image_description* outputDescription, float effectiveSdrWhite, bool automaticHdrAvailable
  ) {
    ColorDescription description;
    description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4;
    description.data.primaries_named = WP_COLOR_MANAGER_V1_PRIMARIES_SRGB;
    if (outputDescription == nullptr) {
      if (automaticHdrAvailable) {
        // The compositor accepts HDR content while the display is still SDR.
        // Keep its current SDR destination separate from the logical PQ range
        // so clients can request HDR without waiting for an HDR scanout first.
        description.data.has_mastering_display_primaries = true;
        wlr_color_primaries_from_named(&description.data.mastering_display_primaries, WLR_COLOR_NAMED_PRIMARIES_SRGB);
        description.data.has_mastering_luminance = true;
        description.data.mastering_luminance = {
            .min = description.luminances.min,
            .max = description.luminances.max,
        };
        description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ;
        description.data.primaries_named = WP_COLOR_MANAGER_V1_PRIMARIES_BT2020;
        description.luminances = defaultColorLuminances(description.data.tf_named);
        description.luminances.reference = effectiveSdrWhite;
        description.customLuminances = true;
        description.requiresHdrOutput = true;
      }
      return description;
    }

    description.data.tf_named = wlr_color_manager_v1_transfer_function_from_wlr(outputDescription->transfer_function);
    description.data.primaries_named = wlr_color_manager_v1_primaries_from_wlr(outputDescription->primaries);
    description.luminances = defaultColorLuminances(description.data.tf_named);
    if (description.data.tf_named == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ) {
      description.luminances.reference = effectiveSdrWhite;
      description.customLuminances = true;
      description.requiresHdrOutput = true;
    }
    if (primariesSet(outputDescription->mastering_display_primaries)) {
      description.data.has_mastering_display_primaries = true;
      description.data.mastering_display_primaries = outputDescription->mastering_display_primaries;
    }
    if (outputDescription->mastering_luminance.max > outputDescription->mastering_luminance.min) {
      description.data.has_mastering_luminance = true;
      description.data.mastering_luminance = {
          .min = static_cast<float>(outputDescription->mastering_luminance.min),
          .max = static_cast<float>(outputDescription->mastering_luminance.max),
      };
    }
    description.data.max_cll = static_cast<uint32_t>(std::lround(outputDescription->max_cll));
    description.data.max_fall = static_cast<uint32_t>(std::lround(outputDescription->max_fall));
    return description;
  }

  ColorDescription characterizedOutputDescription(
      ColorDescription description, const PanelColorimetry* panel, IccProfileStore iccProfile,
      SharedColorTransform decodeTransform
  ) {
    // HDR (PQ) descriptions keep their BT.2020 encoding contract, including
    // the automatic-HDR offer; only SDR descriptions reflect the panel.
    if (panel == nullptr || description.data.tf_named == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ) {
      return description;
    }
    description.data.primaries_named = 0;
    description.customPrimaries = panel->primaries;
    description.data.tf_named = 0;
    switch (panel->transfer.kind) {
    case PanelTransfer::Kind::Srgb:
      description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB;
      break;
    case PanelTransfer::Kind::Gamma22:
      description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22;
      break;
    case PanelTransfer::Kind::Curve: {
      // A curve that is exactly a named power is stated by name, the same
      // spelling the parametric creator uses, so one curve never has two.
      if (const uint32_t named = namedTransferForPower(panel->transfer.exponent); named != 0) {
        description.data.tf_named = named;
        break;
      }
      // The profile states the curve exactly; tf_power restates it only when
      // it is a power, so the two representations never disagree.
      description.tfPower = panel->transfer.exponent;
      description.decodeTransform = std::move(decodeTransform);
      break;
    }
    }
    description.iccProfile = std::move(iccProfile);
    return description;
  }

  ClientIccDescription clientIccDescription(std::span<const uint8_t> iccBytes, IccPayloadRelease release) {
    // Wire-level set_icc_file enforces the size contract first (bad_size);
    // repeating it here keeps the validation vocabulary whole for callers that
    // hand bytes over without the request, and pins the limit in unit tests.
    if (iccBytes.empty()) {
      return {.description = std::nullopt, .error = "empty ICC profile data"};
    }
    if (iccBytes.size() > kClientIccSizeLimit) {
      return {.description = std::nullopt, .error = "ICC profile exceeds the 32 MB limit"};
    }
    // The ICC.1 profile header is 128 bytes; the version field's major
    // version is its byte 8. The protocol admits exactly versions 2 and 4.
    if (iccBytes.size() < 128) {
      return {.description = std::nullopt, .error = "truncated ICC profile (header incomplete)"};
    }
    const uint8_t versionMajor = iccBytes[8];
    if (versionMajor != 2 && versionMajor != 4) {
      return {.description = std::nullopt, .error = "unsupported ICC profile version (must be 2 or 4)"};
    }
    // The bytes are client-supplied up to 32 MB: structural bounds are
    // re-checked at this untrusted boundary before any parser sees them.
    if (const std::string structureError = iccStructureError(iccBytes); !structureError.empty()) {
      return {.description = std::nullopt, .error = structureError};
    }
    const IccParse parsed = parseIccProfile(iccBytes, IccClassScope::DisplayOrColorSpace);
    if (!parsed.colorimetry) {
      return {.description = std::nullopt, .error = parsed.error.empty() ? "unsupported ICC profile" : parsed.error};
    }
    const PanelColorimetry& colorimetry = *parsed.colorimetry;
    const TransferFit fit = fitTransfer(colorimetry.transfer);

    ColorDescription description;
    description.data.primaries_named = 0;
    description.customPrimaries = colorimetry.primaries;
    switch (fit.kind) {
    case TransferFit::Kind::Srgb:
      description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB;
      break;
    case TransferFit::Kind::Gamma22:
      description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22;
      break;
    case TransferFit::Kind::Linear:
      description.data.tf_named = WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR;
      break;
    case TransferFit::Kind::Unsupported:
      // A curve with no exact named equivalent: the renderer cannot paint it,
      // and substituting the nearest curve would misrepresent the profile to
      // the client, so the profile is refused ('unsupported') instead.
      return {
          .description = std::nullopt,
          .error = "unsupported transfer curve (only linear, sRGB and gamma 2.2 are representable)",
      };
    }
    description.luminances = defaultColorLuminances(description.data.tf_named);
    // The client's exact bytes, never a reserialization: get_information's
    // icc_file event must hand back precisely what set_icc_file received.
    description.iccProfile = iccStoreForFileProfile(iccBytes, std::move(release));
    return {.description = std::move(description), .error = {}};
  }

  uint32_t namedTransferForPower(float exponent) {
    // 1e-3 matches the exact-match tolerance fitTransfer uses for named
    // curves, so a curve accepted here and the same curve fitted there agree.
    constexpr float kTolerance = 1e-3F;
    if (std::abs(exponent - 1.0F) <= kTolerance) {
      return WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR;
    }
    if (std::abs(exponent - 2.2F) <= kTolerance) {
      return WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22;
    }
    return 0;
  }

  bool parametricDescription(const ColorDescription& description) {
    return description.data.tf_named != 0 || description.tfPower > 0.0F;
  }

  bool renderablePrimaries(const wlr_color_primaries& primaries) {
    const auto& white = primaries.white;
    if (white.x <= 0.0F || white.y <= 0.0F || white.x + white.y >= 1.0F) {
      return false;
    }
    std::array<std::array<float, 3>, 3> xyz{};
    const std::array points{primaries.red, primaries.green, primaries.blue};
    for (size_t i = 0; i < points.size(); ++i) {
      if (points[i].y == 0.0F) {
        return false;
      }
      xyz[i] = {points[i].x / points[i].y, 1.0F, (1.0F - points[i].x - points[i].y) / points[i].y};
    }
    // Validate the same float XYZ basis the renderer inverts. Reject poorly
    // conditioned bases before an untrusted description can reach its assert.
    const auto& r = xyz[0];
    const auto& g = xyz[1];
    const auto& b = xyz[2];
    const std::array terms{r[0] * g[1] * b[2], g[0] * b[1] * r[2], b[0] * r[1] * g[2],
                           b[0] * g[1] * r[2], g[0] * r[1] * b[2], r[0] * b[1] * g[2]};
    const float determinant = terms[0] + terms[1] + terms[2] - terms[3] - terms[4] - terms[5];
    float magnitude = 0.0F;
    for (const float term : terms) {
      magnitude += std::abs(term);
    }
    if (!std::isfinite(determinant) || std::abs(determinant) <= 0.000001F * magnitude) {
      return false;
    }
    const float x = white.x / white.y;
    const float z = (1.0F - white.x - white.y) / white.y;
    // Bradford adaptation divides by these source cone responses.
    return 0.8951F * x + 0.2664F - 0.1614F * z > 0.000001F
        && -0.7502F * x + 1.7135F + 0.0367F * z > 0.000001F
        && 0.0389F * x - 0.0685F + 1.0296F * z > 0.000001F;
  }

} // namespace umbriel
