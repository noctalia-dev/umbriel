#include "server/ipc/display_report.h"

#include "config/config.h"
#include "output/output.h"
#include "output/output_topology.h"
#include "scene/color_description.h"
#include "view/view.h"
#include "wlr.h"

#include <cctype>
#include <drm_fourcc.h>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>

namespace umbriel {

  namespace {
    std::string fourccName(uint32_t format) {
      if (format == DRM_FORMAT_INVALID) {
        return "invalid";
      }
      std::string name(4, '?');
      for (size_t i = 0; i < name.size(); ++i) {
        const auto value = static_cast<unsigned char>((format >> (i * 8)) & 0xFFU);
        name[i] = std::isprint(value) != 0 ? static_cast<char>(value) : '?';
      }
      return name;
    }

    const char* transferFunctionName(wlr_color_transfer_function value) {
      switch (value) {
      case WLR_COLOR_TRANSFER_FUNCTION_SRGB:
        return "sRGB";
      case WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ:
        return "PQ";
      case WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR:
        return "extended linear";
      case WLR_COLOR_TRANSFER_FUNCTION_GAMMA22:
        return "gamma 2.2";
      case WLR_COLOR_TRANSFER_FUNCTION_BT1886:
        return "BT.1886";
      }
      return "unknown";
    }

    const char* primariesName(wlr_color_named_primaries value) {
      switch (value) {
      case WLR_COLOR_NAMED_PRIMARIES_SRGB:
        return "sRGB";
      case WLR_COLOR_NAMED_PRIMARIES_BT2020:
        return "BT.2020";
      }
      return "unknown";
    }

    const char* panelTransferName(const PanelTransfer& transfer) {
      switch (transfer.kind) {
      case PanelTransfer::Kind::Srgb:
        return "srgb";
      case PanelTransfer::Kind::Gamma22:
        return "gamma22";
      case PanelTransfer::Kind::Curve:
        return "curve";
      }
      return "unknown";
    }

    const char* protocolTransferFunctionName(uint32_t value) {
      switch (value) {
      case 0:
        return "none";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886:
        return "BT.1886";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22:
        return "gamma 2.2";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA28:
        return "gamma 2.8";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST240:
        return "ST 240";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR:
        return "extended linear";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_100:
        return "log 100";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_316:
        return "log 316";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_XVYCC:
        return "xvYCC";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB:
        return "sRGB";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_SRGB:
        return "extended sRGB";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ:
        return "PQ";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST428:
        return "ST 428";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_HLG:
        return "HLG";
      case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4:
        return "compound power 2.4";
      default:
        return "unknown";
      }
    }

    const char* protocolPrimariesName(uint32_t value) {
      switch (value) {
      case 0:
        return "none";
      case WP_COLOR_MANAGER_V1_PRIMARIES_SRGB:
        return "sRGB";
      case WP_COLOR_MANAGER_V1_PRIMARIES_PAL_M:
        return "PAL-M";
      case WP_COLOR_MANAGER_V1_PRIMARIES_PAL:
        return "PAL";
      case WP_COLOR_MANAGER_V1_PRIMARIES_NTSC:
        return "NTSC";
      case WP_COLOR_MANAGER_V1_PRIMARIES_GENERIC_FILM:
        return "generic film";
      case WP_COLOR_MANAGER_V1_PRIMARIES_BT2020:
        return "BT.2020";
      case WP_COLOR_MANAGER_V1_PRIMARIES_CIE1931_XYZ:
        return "CIE 1931 XYZ";
      case WP_COLOR_MANAGER_V1_PRIMARIES_DCI_P3:
        return "DCI-P3";
      case WP_COLOR_MANAGER_V1_PRIMARIES_DISPLAY_P3:
        return "Display P3";
      case WP_COLOR_MANAGER_V1_PRIMARIES_ADOBE_RGB:
        return "Adobe RGB";
      default:
        return "unknown";
      }
    }

    nlohmann::json supportedTransferFunctions(uint32_t supported) {
      nlohmann::json names = nlohmann::json::array();
      constexpr wlr_color_transfer_function values[] = {
          WLR_COLOR_TRANSFER_FUNCTION_SRGB,       WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
          WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
          WLR_COLOR_TRANSFER_FUNCTION_BT1886,
      };
      for (const auto value : values) {
        if ((supported & value) != 0) {
          names.push_back(transferFunctionName(value));
        }
      }
      return names;
    }

    nlohmann::json supportedPrimaries(uint32_t supported) {
      nlohmann::json names = nlohmann::json::array();
      constexpr wlr_color_named_primaries values[] = {
          WLR_COLOR_NAMED_PRIMARIES_SRGB,
          WLR_COLOR_NAMED_PRIMARIES_BT2020,
      };
      for (const auto value : values) {
        if ((supported & value) != 0) {
          names.push_back(primariesName(value));
        }
      }
      return names;
    }

    nlohmann::json xy(const wlr_color_cie1931_xy& value) { return {{"x", value.x}, {"y", value.y}}; }
  } // namespace

  std::string surfaceTransferLabel(const ColorDescription* description) {
    if (description == nullptr) {
      return "none";
    }
    if (description->data.tf_named != 0) {
      return protocolTransferFunctionName(description->data.tf_named);
    }
    if (description->tfPower > 0.0F) {
      return std::format("power {:.4g}", description->tfPower);
    }
    return "unspecified";
  }

  nlohmann::json colorReport(
      const OutputTopology& topology, std::span<const std::unique_ptr<View>> views, bool colorManagement,
      const wlr_renderer& renderer, const SurfaceDescriptionFn& surfaceDescription
  ) {
    nlohmann::json outputs = nlohmann::json::array();
    for (const auto& output : topology.all()) {
      const wlr_output* wlrOutput = output->wlr();
      const wlr_output_image_description* description = wlrOutput->image_description;
      const bool hdrRequested = output->color().hdrRequested();
      const PanelColorimetry* panel = output->color().panel().colorimetry();
      nlohmann::json entry = {
          {"name", wlrOutput->name},
          {"enabled", wlrOutput->enabled},
          {"hdr_mode", hdrModeName(output->settings().hdr())},
          {"hdr_requested", hdrRequested},
          {"hdr_active", output->color().hdrActive()},
          {"fallback_reason", hdrRequested ? output->color().hdrFallbackReason() : ""},
          {"render_format", fourccName(wlrOutput->render_format)},
          {"transfer_function", description != nullptr ? transferFunctionName(description->transfer_function) : "none"},
          {"primaries", description != nullptr ? primariesName(description->primaries) : "none"},
          {"sdr_white", output->color().sdrWhite()},
          {"sdr_transfer", output->settings().sdrTransfer() == SdrTransfer::Srgb ? "srgb" : "gamma22"},
          {"color_profile", output->settings().colorProfile()},
          {"color_profile_resolved", output->color().panel().source()},
          {"sdr_gamut", output->settings().sdrGamut() == SdrGamut::Srgb ? "srgb" : "native"},
          // True while the characterized SDR gamut transform is staged on the
          // frame path ("native" stages nothing, pixels stay pass-through).
          {"sdr_gamut_staged", output->color().sdrTransform() != nullptr},
          {"vcgt_staged", output->color().sdrCalibrated()},
          {"bit_depth", output->settings().bitDepth()},
          {"bit_depth_active", output->color().tenBitActive()},
          {"bit_depth_fallback_reason", output->color().bitDepthFallbackReason()},
          {"supported_transfer_functions", supportedTransferFunctions(wlrOutput->supported_transfer_functions)},
          {"supported_primaries", supportedPrimaries(wlrOutput->supported_primaries)},
          {"max_cll", description != nullptr ? description->max_cll : 0.0},
          {"max_fall", description != nullptr ? description->max_fall : 0.0},
      };
      // Derived panel characterization: null while inert.
      entry["panel_primaries"] = nullptr;
      entry["panel_transfer"] = nullptr;
      if (panel != nullptr) {
        entry["panel_primaries"] = {
            {"red", xy(panel->primaries.red)},
            {"green", xy(panel->primaries.green)},
            {"blue", xy(panel->primaries.blue)},
            {"white", xy(panel->primaries.white)},
        };
        entry["panel_transfer"] = panelTransferName(panel->transfer);
      }
      entry["mastering_display_primaries"] = nullptr;
      entry["mastering_luminance"] = nullptr;
      if (description != nullptr) {
        const auto& primaries = description->mastering_display_primaries;
        if (primaries.white.x != 0.0 || primaries.white.y != 0.0) {
          entry["mastering_display_primaries"] = {
              {"red", xy(primaries.red)},
              {"green", xy(primaries.green)},
              {"blue", xy(primaries.blue)},
              {"white", xy(primaries.white)},
          };
        }
        if (description->mastering_luminance.max > description->mastering_luminance.min) {
          entry["mastering_luminance"] = {
              {"min", description->mastering_luminance.min},
              {"max", description->mastering_luminance.max},
          };
        }
      }
      outputs.push_back(std::move(entry));
    }

    nlohmann::json surfaces = nlohmann::json::array();
    for (const auto& view : views) {
      if (!view->mapped()) {
        continue;
      }
      const ColorDescription* description = surfaceDescription(view->role().surface());
      const wlr_image_description_v1_data* data = description != nullptr ? &description->data : nullptr;
      nlohmann::json entry = {
          {"id", view->foreign().identifier() != nullptr ? view->foreign().identifier() : ""},
          {"app_id", view->role().appId() != nullptr ? view->role().appId() : ""},
          {"title", view->role().title() != nullptr ? view->role().title() : ""},
          {"transfer_function", surfaceTransferLabel(description)},
          {"primaries",
           data != nullptr && data->primaries_named == 0
               ? "custom"
               : protocolPrimariesName(data != nullptr ? data->primaries_named : 0)},
          {"max_cll", data != nullptr ? data->max_cll : 0},
          {"max_fall", data != nullptr ? data->max_fall : 0},
      };
      entry["mastering_display_primaries"] = nullptr;
      entry["mastering_luminance"] = nullptr;
      if (data != nullptr && data->has_mastering_display_primaries) {
        const auto& primaries = data->mastering_display_primaries;
        entry["mastering_display_primaries"] = {
            {"red", xy(primaries.red)},
            {"green", xy(primaries.green)},
            {"blue", xy(primaries.blue)},
            {"white", xy(primaries.white)},
        };
      }
      if (data != nullptr && data->has_mastering_luminance) {
        entry["mastering_luminance"] = {
            {"min", data->mastering_luminance.min},
            {"max", data->mastering_luminance.max},
        };
      }
      surfaces.push_back(std::move(entry));
    }

    return {
        {"color_manager", colorManagement},
        {"renderer",
         {
             {"input_color_transform", renderer.features.input_color_transform},
             {"output_color_transform", renderer.features.output_color_transform},
             {"timeline", renderer.features.timeline},
         }},
        {"outputs", std::move(outputs)},
        {"surfaces", std::move(surfaces)},
    };
  }

  nlohmann::json tearingReport(
      const OutputTopology& topology, std::span<const std::unique_ptr<View>> views,
      wlr_tearing_control_manager_v1* tearing
  ) {
    nlohmann::json outputs = nlohmann::json::array();
    for (const auto& output : topology.all()) {
      const bool requested = output->presentation().tearingRequested();
      nlohmann::json entry = {
          {"name", output->wlr()->name},
          {"allowed", output->settings().allowTearing()},
          {"requested", requested},
          {"last_commit_tearing", output->presentation().lastCommitTearing()},
          {"fallback_reason", requested ? output->presentation().tearingFallbackReason() : ""},
      };
      entry["last_presentation_flags"] = nullptr;
      entry["last_presentation_presented"] = nullptr;
      entry["last_presentation_vsync"] = nullptr;
      if (output->presentation().lastPresented()) {
        entry["last_presentation_presented"] = *output->presentation().lastPresented();
      }
      if (output->presentation().lastFlags()) {
        entry["last_presentation_flags"] = *output->presentation().lastFlags();
      }
      if (const std::optional<bool> vsync = output->presentation().lastVsync()) {
        entry["last_presentation_vsync"] = *vsync;
      }
      outputs.push_back(std::move(entry));
    }

    nlohmann::json surfaces = nlohmann::json::array();
    for (const auto& view : views) {
      if (!view->mapped()) {
        continue;
      }
      Output* output = Output::from(view->currentOutput());
      nlohmann::json entry = {
          {"id", view->foreign().identifier() != nullptr ? view->foreign().identifier() : ""},
          {"app_id", view->role().appId() != nullptr ? view->role().appId() : ""},
          {"title", view->role().title() != nullptr ? view->role().title() : ""},
          {"output", output != nullptr ? output->wlr()->name : ""},
          {"hint", presentsAsync(tearing, view->role().surface()) ? "async" : "vsync"},
          {"fullscreen", view->role().currentFullscreen()},
          {"eligible", output != nullptr && output->presentation().tearingEligible(view.get())},
      };
      entry["rule_override"] = nullptr;
      if (const std::optional<bool> rule = view->rules().tearingOverride()) {
        entry["rule_override"] = *rule;
      }
      surfaces.push_back(std::move(entry));
    }

    return {
        {"protocol", tearing != nullptr},
        {"outputs", std::move(outputs)},
        {"surfaces", std::move(surfaces)},
    };
  }

} // namespace umbriel
