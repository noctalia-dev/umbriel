#include "output/colorimetry.h"

#include "output/colorimetry_internal.h"
#include "output/hdr_metadata.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

extern "C" {
#include <libdisplay-info/edid.h>
#include <libdisplay-info/info.h>
}

namespace umbriel {

  namespace {

    constexpr size_t kEncodeLutDim = 1024;

    float srgbEncode(float linear) {
      // Exact endpoints keep baked LUT ramps anchored at 0 and 65535.
      if (linear >= 1.0F) {
        return 1.0F;
      }
      return linear <= 0.0031308F ? 12.92F * linear : 1.055F * std::pow(linear, 1.0F / 2.4F) - 0.055F;
    }

    float clampedUnit(float value) { return std::clamp(value, 0.0F, 1.0F); }

    wlr_color_cie1931_xy lerpXy(const wlr_color_cie1931_xy& from, const wlr_color_cie1931_xy& to, float amount) {
      return {
          .x = from.x + (to.x - from.x) * amount,
          .y = from.y + (to.y - from.y) * amount,
      };
    }

    std::vector<float> samplesFromEncode(float (*encode)(float, float), float shape) {
      std::vector<float> samples(color_detail::kCurveSamples);
      for (size_t index = 0; index < color_detail::kCurveSamples; ++index) {
        samples[index] = encode(color_detail::encodeGridLinear(index, color_detail::kCurveSamples), shape);
      }
      return samples;
    }

    void identityMatrix(float matrix[9]) {
      constexpr float identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
      std::copy(identity + 0, identity + 9, matrix);
    }

    void multiplyMatrix3(const double left[9], const double right[9], double out[9]) {
      double product[9];
      for (size_t row = 0; row < 3; ++row) {
        for (size_t column = 0; column < 3; ++column) {
          product[row * 3 + column] = left[row * 3] * right[column]
              + left[row * 3 + 1] * right[3 + column]
              + left[row * 3 + 2] * right[6 + column];
        }
      }
      std::copy(product, product + 9, out);
    }

    void xyzFromXy(wlr_color_cie1931_xy xy, double out[3]) {
      if (!std::isfinite(xy.x) || !std::isfinite(xy.y) || xy.y <= 0.0F) {
        out[0] = out[1] = out[2] = 0.0;
        return;
      }
      out[0] = static_cast<double>(xy.x) / xy.y;
      out[1] = 1.0;
      out[2] = (1.0 - static_cast<double>(xy.x) - xy.y) / xy.y;
    }

    // RGB -> XYZ as row-major 3x3, primaries in columns scaled so the white
    // is the image of (1,1,1). False for degenerate chromaticities.
    bool primariesToXyzMatrix(const wlr_color_primaries& primaries, double matrix[9]) {
      // Row-major with each primary as a column: colorants[3 * row + column]
      // is the `row`-th XYZ component of the `column`-th primary.
      double colorants[9];
      const wlr_color_cie1931_xy chromaticities[3] = {primaries.red, primaries.green, primaries.blue};
      for (size_t column = 0; column < 3; ++column) {
        double primary[3];
        xyzFromXy(chromaticities[column], primary);
        if (primary[0] == 0.0 && primary[1] == 0.0 && primary[2] == 0.0) {
          return false;
        }
        for (size_t row = 0; row < 3; ++row) {
          colorants[3 * row + column] = primary[row];
        }
      }
      double white[3];
      xyzFromXy(primaries.white, white);
      if (white[1] == 0.0) {
        return false;
      }
      double inverse[9];
      if (!color_detail::invert3x3(colorants, inverse)) {
        return false;
      }
      double scale[3];
      for (size_t row = 0; row < 3; ++row) {
        scale[row] = inverse[row * 3] * white[0] + inverse[row * 3 + 1] * white[1] + inverse[row * 3 + 2] * white[2];
      }
      for (size_t row = 0; row < 3; ++row) {
        for (size_t column = 0; column < 3; ++column) {
          matrix[row * 3 + column] = scale[column] * colorants[row * 3 + column];
        }
      }
      return true;
    }

  } // namespace

  void ColorTransformDeleter::operator()(wlr_color_transform* transform) const { wlr_color_transform_unref(transform); }

  SharedColorTransform shareColorTransform(wlr_color_transform* transform) {
    if (transform == nullptr) {
      return nullptr;
    }
    return SharedColorTransform(transform, ColorTransformDeleter{});
  }

  float panelEncodeSample(const PanelTransfer& transfer, float linear) {
    const float x = clampedUnit(linear);
    switch (transfer.kind) {
    case PanelTransfer::Kind::Srgb:
      return srgbEncode(x);
    case PanelTransfer::Kind::Gamma22:
      return std::pow(x, 1.0F / 2.2F);
    case PanelTransfer::Kind::Curve:
      break;
    }
    if (transfer.encode.empty()) {
      return x;
    }
    const float position = color_detail::encodeGridPosition(x, transfer.encode.size());
    const auto lower = static_cast<size_t>(position);
    const size_t upper = std::min(lower + 1, transfer.encode.size() - 1);
    const float fraction = position - static_cast<float>(lower);
    return transfer.encode[lower] + (transfer.encode[upper] - transfer.encode[lower]) * fraction;
  }

  float panelDecodeSample(const PanelTransfer& transfer, float encoded) {
    const float x = clampedUnit(encoded);
    switch (transfer.kind) {
    case PanelTransfer::Kind::Srgb:
      // Exact piecewise inverse of srgbEncode.
      return x <= 0.04045F ? x / 12.92F : std::pow((x + 0.055F) / 1.055F, 2.4F);
    case PanelTransfer::Kind::Gamma22:
      return std::pow(x, 2.2F);
    case PanelTransfer::Kind::Curve:
      break;
    }
    if (transfer.exponent > 0.0F) {
      return std::pow(x, transfer.exponent);
    }
    if (transfer.encode.empty()) {
      return x;
    }
    // Invert the monotone encode table on its quadratic grid: bracket the
    // signal between two samples, then interpolate the linear position.
    size_t lower = 0;
    size_t upper = transfer.encode.size() - 1;
    while (upper - lower > 1) {
      const size_t middle = lower + (upper - lower) / 2;
      if (transfer.encode[middle] <= x) {
        lower = middle;
      } else {
        upper = middle;
      }
    }
    const float span = transfer.encode[upper] - transfer.encode[lower];
    const float fraction = span > 0.0F ? (x - transfer.encode[lower]) / span : 0.0F;
    const float position = (static_cast<float>(lower) + fraction) / static_cast<float>(transfer.encode.size() - 1);
    return position * position;
  }

  TransferFit fitTransfer(const PanelTransfer& transfer) {
    switch (transfer.kind) {
    case PanelTransfer::Kind::Srgb:
      return {.kind = TransferFit::Kind::Srgb};
    case PanelTransfer::Kind::Gamma22:
      return {.kind = TransferFit::Kind::Gamma22};
    case PanelTransfer::Kind::Curve:
      break;
    }
    // A sampled curve (including the empty identity table) is classified only
    // against shapes the buffer setter can paint exactly. Geometric probes
    // reach the shadow toes a uniform probe grid cannot see, where the named
    // curves differ most.
    constexpr float kMatchTolerance = 1e-3F;
    bool matchesLinear = true;
    bool matchesSrgb = true;
    bool matchesGamma22 = true;
    for (int probe = 0; probe <= 384; ++probe) {
      const float linear =
          probe <= 256 ? static_cast<float>(probe) / 256.0F : std::pow(2.0F, -static_cast<float>(probe - 256) / 8.0F);
      const float encoded = panelEncodeSample(transfer, linear);
      if (std::abs(encoded - linear) > kMatchTolerance) {
        matchesLinear = false;
      }
      if (std::abs(encoded - srgbEncode(linear)) > kMatchTolerance) {
        matchesSrgb = false;
      }
      if (std::abs(encoded - std::pow(linear, 1.0F / 2.2F)) > kMatchTolerance) {
        matchesGamma22 = false;
      }
    }
    if (matchesLinear) {
      return {.kind = TransferFit::Kind::Linear};
    }
    if (matchesSrgb) {
      return {.kind = TransferFit::Kind::Srgb};
    }
    if (matchesGamma22) {
      return {.kind = TransferFit::Kind::Gamma22};
    }
    return {.kind = TransferFit::Kind::Unsupported};
  }

  void sdrGamutMatrix(const wlr_color_primaries& panel, float wideness, float matrix[9]) {
    wlr_color_primaries srgb{};
    wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
    const float amount = std::clamp(wideness, 0.0F, 1.0F);
    if (amount >= 1.0F) {
      // Native: content is already in the panel's gamut, so the mapping is the
      // identity and only the panel TRC would remain (the runtime stages
      // nothing at all instead, see sdrGamutStaged).
      identityMatrix(matrix);
      return;
    }
    wlr_color_primaries source = srgb;
    if (amount > 0.0F) {
      // Linear interpolation between the two gamuts; the primaries slide while
      // the white stays the source white.
      source = {
          .red = lerpXy(srgb.red, panel.red, amount),
          .green = lerpXy(srgb.green, panel.green, amount),
          .blue = lerpXy(srgb.blue, panel.blue, amount),
          .white = srgb.white,
      };
    }
    // White-preserving (relative colorimetric) mapping: source white lands on
    // the panel white exactly, so switching native <-> srgb never changes how
    // white renders and non-D65 panels neither tint nor clip it. Only chroma
    // is confined: the source primaries are converted through the panel's
    // colorimetry with one Bradford adaptation step between the two whites.
    double sourceToXyz[9];
    double panelToXyz[9];
    double xyzToPanel[9];
    double sourceWhite[3];
    double panelWhite[3];
    if (!primariesToXyzMatrix(source, sourceToXyz)
        || !primariesToXyzMatrix(panel, panelToXyz)
        || !color_detail::invert3x3(panelToXyz, xyzToPanel)) {
      identityMatrix(matrix);
      return;
    }
    xyzFromXy(source.white, sourceWhite);
    xyzFromXy(panel.white, panelWhite);
    double adapt[9];
    color_detail::bradfordAdapt(sourceWhite, panelWhite, adapt);
    double adaptedSource[9];
    double composed[9];
    multiplyMatrix3(adapt, sourceToXyz, adaptedSource);
    multiplyMatrix3(xyzToPanel, adaptedSource, composed);
    for (size_t index = 0; index < 9; ++index) {
      matrix[index] = static_cast<float>(composed[index]);
    }
  }

  bool adaptableWhitePoint(float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y) || y <= 0.0F) {
      return false;
    }
    // XYZ at Y = 1, so the response below matches the colorant form the scene
    // half of the mapping uses.
    const float coneX = x / y;
    const float coneZ = (1.0F - x - y) / y;
    return 0.8951F * coneX + 0.2664F - 0.1614F * coneZ > 0.000001F
        && -0.7502F * coneX + 1.7135F + 0.0367F * coneZ > 0.000001F
        && 0.0389F * coneX - 0.0685F + 1.0296F * coneZ > 0.000001F;
  }

  wlr_color_transform* buildSdrGamutTransform(const PanelColorimetry& panel) {
    // A white point the adaptation cannot reach would leave the matrix at the
    // identity while the output still advertises the panel, so refuse the
    // transform instead: without it nothing is staged and nothing is claimed.
    if (!adaptableWhitePoint(panel.primaries.white.x, panel.primaries.white.y)) {
      return nullptr;
    }
    float matrix[9];
    sdrGamutMatrix(panel.primaries, 0.0F, matrix);
    wlr_color_transform* matrixStage = wlr_color_transform_init_matrix(matrix);
    if (matrixStage == nullptr) {
      return nullptr;
    }

    wlr_color_transform* stages[3] = {matrixStage, nullptr, nullptr};
    size_t stageCount = 2;
    switch (panel.transfer.kind) {
    case PanelTransfer::Kind::Srgb:
      stages[1] = wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
      break;
    case PanelTransfer::Kind::Gamma22:
      stages[1] = wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
      break;
    case PanelTransfer::Kind::Curve: {
      // The sampled curve is split around an analytic stage: the renderer's
      // gamma 2.2 stage carries the near-vertical shadow slope exactly, and
      // the LUT only corrects the residual, which is flat enough for the LUT's
      // uniform linear sampling to follow without shadow error.
      stages[1] = wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22);
      std::vector<uint16_t> lut(kEncodeLutDim);
      for (size_t index = 0; index < lut.size(); ++index) {
        const float corrected = static_cast<float>(index) / static_cast<float>(lut.size() - 1);
        const float encoded = panelEncodeSample(panel.transfer, std::pow(corrected, 2.2F));
        lut[index] = static_cast<uint16_t>(std::lround(clampedUnit(encoded) * 65535.0F));
      }
      stages[2] = wlr_color_transform_init_lut_3x1d(lut.size(), lut.data(), lut.data(), lut.data());
      stageCount = 3;
      break;
    }
    }
    bool failed = stages[1] == nullptr;
    if (stageCount == 3) {
      failed = failed || stages[2] == nullptr;
    }
    if (failed) {
      for (size_t index = 0; index < stageCount; ++index) {
        if (stages[index] != nullptr) {
          wlr_color_transform_unref(stages[index]);
        }
      }
      return nullptr;
    }

    wlr_color_transform* pipeline = wlr_color_transform_init_pipeline(stages, stageCount);
    for (size_t index = 0; index < stageCount; ++index) {
      wlr_color_transform_unref(stages[index]);
    }
    return pipeline;
  }

  wlr_color_transform* buildPanelDecodeTransform(const PanelColorimetry& panel) {
    // A named curve and an exact power decode analytically on the content
    // path; only a sampled table needs one here.
    if (panel.transfer.kind != PanelTransfer::Kind::Curve || panel.transfer.exponent > 0.0F) {
      return nullptr;
    }
    std::vector<uint16_t> lut(color_detail::kCurveSamples);
    for (size_t index = 0; index < lut.size(); ++index) {
      const float encoded = static_cast<float>(index) / static_cast<float>(lut.size() - 1);
      lut[index] =
          static_cast<uint16_t>(std::lround(clampedUnit(panelDecodeSample(panel.transfer, encoded)) * 65535.0F));
    }
    return wlr_color_transform_init_lut_3x1d(lut.size(), lut.data(), lut.data(), lut.data());
  }

  IccProfileStore iccStoreForFileProfile(std::span<const uint8_t> fileBytes, IccPayloadRelease release) {
    if (fileBytes.empty()) {
      return {};
    }
    // The store is the file exactly as read: get_information advertises the
    // profile the user configured, quirks and all.
    IccProfileStore payload = std::make_shared<const std::vector<uint8_t>>(fileBytes.begin(), fileBytes.end());
    if (!release) {
      return payload;
    }
    // This copy shares the bytes but owns the charge: the deleter lives in the
    // control block, so it runs when the last copy dies no matter who kept it
    // alive, and the captured payload keeps the bytes valid meanwhile.
    return IccProfileStore(payload.get(), [payload, release = std::move(release)](const std::vector<uint8_t>*) {
      release();
    });
  }

  std::optional<PanelColorimetry>
  panelColorimetryFromEdid(std::span<const uint8_t> edid, const wlr_color_primaries* defaultPrimaries) {
    if (edid.empty() || defaultPrimaries == nullptr || !validDisplayPrimaries(*defaultPrimaries)) {
      return std::nullopt;
    }
    std::unique_ptr<di_info, decltype(&di_info_destroy)> info(
        di_info_parse_edid(edid.data(), edid.size()), di_info_destroy
    );
    if (!info) {
      return std::nullopt;
    }
    const di_edid* parsed = di_info_get_edid(info.get());
    if (parsed == nullptr) {
      return std::nullopt;
    }

    PanelColorimetry panel{
        .primaries = *defaultPrimaries,
        .transfer = {},
    };
    if (const di_edid_chromaticity_coords* coords = di_edid_get_chromaticity_coords(parsed); coords != nullptr
        && std::isfinite(coords->white_x)
        && std::isfinite(coords->white_y)
        && coords->white_x > 0.0F
        && coords->white_y > 0.0F
        && coords->white_x + coords->white_y <= 1.0F) {
      panel.primaries.white = {.x = coords->white_x, .y = coords->white_y};
    }

    // EDID gamma is the decode exponent; its inverse is the panel encode.
    // Unknown/implausible values fall back to the common 2.2 convention.
    const float gamma = di_edid_get_basic_gamma(parsed);
    if (std::isfinite(gamma) && std::abs(gamma - 2.2F) <= 0.01F) {
      panel.transfer.kind = PanelTransfer::Kind::Gamma22;
    } else if (std::isfinite(gamma) && gamma >= 1.0F && gamma <= 4.0F) {
      panel.transfer.kind = PanelTransfer::Kind::Curve;
      panel.transfer.exponent = gamma;
      panel.transfer.encode =
          samplesFromEncode([](float linear, float shape) { return std::pow(linear, 1.0F / shape); }, gamma);
    } else {
      panel.transfer.kind = PanelTransfer::Kind::Gamma22;
    }
    return panel;
  }

  namespace color_detail {

    namespace {

      uint32_t readU32At(std::span<const uint8_t> data, size_t at) {
        return (static_cast<uint32_t>(data[at]) << 24)
            | (static_cast<uint32_t>(data[at + 1]) << 16)
            | (static_cast<uint32_t>(data[at + 2]) << 8)
            | static_cast<uint32_t>(data[at + 3]);
      }

      uint16_t readU16At(std::span<const uint8_t> data, size_t at) {
        return static_cast<uint16_t>((static_cast<uint16_t>(data[at]) << 8) | data[at + 1]);
      }

      // A curv or para tag must declare counts that fit its own tag data.
      std::string_view curveCountError(std::span<const uint8_t> data, size_t tagOffset, size_t tagSize) {
        if (tagSize < 12) {
          return {};
        }
        const uint32_t type = readU32At(data, tagOffset);
        if (type == 0x63757276) { // 'curv'
          const uint32_t count = readU32At(data, tagOffset + 8);
          if (12ULL + 2ULL * count > tagSize) {
            return "ICC curv tag count is not in bounds";
          }
        } else if (type == 0x70617261) { // 'para'
          const uint16_t functionType = readU16At(data, tagOffset + 8);
          constexpr uint32_t parameterCounts[5] = {1, 3, 4, 5, 7};
          if (functionType > 4) {
            return "ICC para tag function type is invalid";
          }
          if (12ULL + 4ULL * parameterCounts[functionType] > tagSize) {
            return "ICC para tag parameters are not in bounds";
          }
        }
        return {};
      }

      bool legacyLutFitsTag(std::span<const uint8_t> tag) {
        if (tag.size() < 4) {
          return true;
        }
        const uint32_t type = readU32At(tag, 0);
        const bool lut16 = type == 0x6d667432; // 'mft2'
        if (!lut16 && type != 0x6d667431) {    // 'mft1'
          return true;
        }
        const size_t headerSize = lut16 ? 52 : 48;
        if (tag.size() < headerSize) {
          return false;
        }
        const size_t inputChannels = tag[8];
        const size_t outputChannels = tag[9];
        const size_t gridPoints = tag[10];
        const size_t inputEntries = lut16 ? readU16At(tag, 48) : 256;
        const size_t outputEntries = lut16 ? readU16At(tag, 50) : 256;
        const size_t tableEntries = inputChannels * inputEntries + outputChannels * outputEntries;
        const size_t availableEntries = (tag.size() - headerSize) / (lut16 ? 2 : 1);
        if (tableEntries > availableEntries) {
          return false;
        }
        // A zero grid size omits the CLUT. Check the product as we go to
        // avoid overflow when a damaged header claims an enormous grid.
        if (gridPoints == 0) {
          return true;
        }
        const size_t availableClut = availableEntries - tableEntries;
        size_t clutEntries = outputChannels;
        for (size_t channel = 0; channel < inputChannels; ++channel) {
          if (clutEntries > availableClut / gridPoints) {
            return false;
          }
          clutEntries *= gridPoints;
        }
        return clutEntries <= availableClut;
      }

    } // namespace

    std::string iccStructureError(std::span<const uint8_t> data) {
      if (data.size() < 128) {
        return "truncated ICC profile (header incomplete)";
      }
      const uint32_t declaredSize = readU32At(data, 0);
      if (declaredSize < 132) {
        return "truncated ICC profile (size field under the tag table)";
      }
      if (declaredSize > data.size()) {
        return "truncated ICC profile (size field exceeds the file)";
      }
      if (data[36] != 'a' || data[37] != 'c' || data[38] != 's' || data[39] != 'p') {
        return "not an ICC profile (magic signature missing)";
      }
      const uint8_t versionMajor = data[8];
      if (versionMajor != 2 && versionMajor != 4) {
        return "unsupported ICC profile version (must be 2 or 4)";
      }
      const uint64_t usable = declaredSize;
      const uint32_t tagCount = readU32At(data, 128);
      if (tagCount > (usable - 132) / 12) {
        return "ICC tag table is not in bounds";
      }
      for (uint32_t index = 0; index < tagCount; ++index) {
        const size_t entry = 132 + 12 * index;
        const uint32_t tagOffset = readU32At(data, entry + 4);
        const uint32_t tagSize = readU32At(data, entry + 8);
        if (tagOffset > usable || tagSize > usable - tagOffset) {
          return "ICC tag entry leaves the profile";
        }
        if (const auto curveError = curveCountError(data, tagOffset, tagSize); !curveError.empty()) {
          return std::string(curveError);
        }
        if (!legacyLutFitsTag(data.subspan(tagOffset, tagSize))) {
          return "ICC LUT table is not in bounds";
        }
      }
      return {};
    }

    bool invert3x3(const double in[9], double out[9]) {
      const double determinant = in[0] * (in[4] * in[8] - in[5] * in[7])
          - in[1] * (in[3] * in[8] - in[5] * in[6])
          + in[2] * (in[3] * in[7] - in[4] * in[6]);
      if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12) {
        return false;
      }
      out[0] = (in[4] * in[8] - in[5] * in[7]) / determinant;
      out[1] = (in[2] * in[7] - in[1] * in[8]) / determinant;
      out[2] = (in[1] * in[5] - in[2] * in[4]) / determinant;
      out[3] = (in[5] * in[6] - in[3] * in[8]) / determinant;
      out[4] = (in[0] * in[8] - in[2] * in[6]) / determinant;
      out[5] = (in[2] * in[3] - in[0] * in[5]) / determinant;
      out[6] = (in[3] * in[7] - in[4] * in[6]) / determinant;
      out[7] = (in[1] * in[6] - in[0] * in[7]) / determinant;
      out[8] = (in[0] * in[4] - in[1] * in[3]) / determinant;
      return true;
    }

    void bradfordAdapt(const double fromXyz[3], const double toXyz[3], double out[9]) {
      constexpr double bradford[9] = {
          0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296,
      };
      double bradfordInverse[9];
      if (!invert3x3(bradford, bradfordInverse)) {
        std::fill(out, out + 9, 0.0);
        out[0] = out[4] = out[8] = 1.0;
        return;
      }
      double fromCones[3];
      double toCones[3];
      for (size_t row = 0; row < 3; ++row) {
        fromCones[row] =
            bradford[row * 3] * fromXyz[0] + bradford[row * 3 + 1] * fromXyz[1] + bradford[row * 3 + 2] * fromXyz[2];
        toCones[row] =
            bradford[row * 3] * toXyz[0] + bradford[row * 3 + 1] * toXyz[1] + bradford[row * 3 + 2] * toXyz[2];
      }
      double scale[3] = {1.0, 1.0, 1.0};
      for (size_t row = 0; row < 3; ++row) {
        if (!std::isfinite(fromCones[row])
            || !std::isfinite(toCones[row])
            || fromCones[row] <= 0.0
            || toCones[row] <= 0.0) {
          std::fill(out, out + 9, 0.0);
          out[0] = out[4] = out[8] = 1.0;
          return;
        }
        scale[row] = toCones[row] / fromCones[row];
      }
      double scaled[9];
      for (size_t row = 0; row < 3; ++row) {
        for (size_t column = 0; column < 3; ++column) {
          scaled[row * 3 + column] = bradford[row * 3 + column] * scale[row];
        }
      }
      double composed[9];
      multiplyMatrix3(bradfordInverse, scaled, composed);
      std::copy(composed, composed + 9, out);
    }

  } // namespace color_detail

} // namespace umbriel
