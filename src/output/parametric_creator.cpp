#include "output/parametric_creator.h"

#include "color-management-v1-server-protocol.h"
#include "output/image_description.h"
#include "output/protocol_color_description.h"
#include "wlr.h"

#include <algorithm>
#include <cstdlib>

namespace umbriel {

  namespace {

    struct ParametricCreator {
      ImageDescriptions& descriptions;
      const SupportedColors& supported;
      ColorDescription description;
      // set_tf_power exponent until create() canonicalizes it to a named curve
      // or refuses the description; 0 when unset.
      float tfPower = 0.0F;
      bool transferFunctionSet = false;
      bool primariesSet = false;
    };

    float decodeCoordinate(int32_t value) { return static_cast<float>(value) / 1'000'000.0F; }

    void handleParametricCreate(wl_client*, wl_resource* resource, uint32_t id) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (!creator->transferFunctionSet || !creator->primariesSet) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INCOMPLETE_SET,
            "transfer function and primaries are required"
        );
        return;
      }
      if (creator->description.data.max_cll != 0
          && creator->description.data.max_fall > creator->description.data.max_cll) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE, "MaxFALL must not exceed MaxCLL"
        );
        return;
      }
      // Version 1 also bounds each content light level by the mastering
      // luminance range; version 2 dropped that requirement (create, "In
      // version 1, these following conditions also result in the
      // invalid_luminance protocol error"). Without an explicit mastering
      // range the target volume is the primary color volume.
      if (wl_resource_get_version(resource) < WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4_SINCE_VERSION) {
        const auto& data = creator->description.data;
        const float minLuminance =
            data.has_mastering_luminance ? data.mastering_luminance.min : creator->description.luminances.min;
        const float maxLuminance =
            data.has_mastering_luminance ? data.mastering_luminance.max : creator->description.luminances.max;
        const auto outsideRange = [&](uint32_t level) {
          const auto value = static_cast<float>(level);
          return level != 0 && (value <= minLuminance || value > maxLuminance);
        };
        if (outsideRange(data.max_cll) || outsideRange(data.max_fall)) {
          wl_resource_post_error(
              resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE,
              "MaxCLL and MaxFALL must lie within the mastering luminance range in version 1"
          );
          return;
        }
      }
      if (creator->description.data.primaries_named == 0
          && !renderablePrimaries(creator->description.customPrimaries)) {
        ImageDescriptions::createFailed(
            resource, id, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED, "unsupported color primaries"
        );
        wl_resource_destroy(resource);
        return;
      }
      if (creator->tfPower > 0.0F) {
        // set_tf_power admits any exponent in [1, 10], but the renderer paints
        // client content through named curves only. The two curves that are
        // exactly a power (linear, gamma 2.2) are canonicalized to their named
        // value; everything else is refused instead of being substituted by a
        // neighbouring curve.
        const uint32_t named = namedTransferForPower(creator->tfPower);
        if (named == 0) {
          ImageDescriptions::createFailed(
              resource, id, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED,
              "the power transfer curve has no named equivalent"
          );
          wl_resource_destroy(resource);
          return;
        }
        creator->description.data.tf_named = named;
        if (!creator->description.customLuminances) {
          creator->description.luminances = defaultColorLuminances(named);
        }
      }
      // The protocol fixes PQ's maximum at minimum + 10000 cd/m² and ignores the supplied maximum.
      if (creator->description.customLuminances
          && creator->description.data.tf_named == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ) {
        creator->description.luminances.max = creator->description.luminances.min + 10000.0F;
      }
      creator->description.requiresHdrOutput =
          creator->description.data.tf_named == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ
          || creator->description.data.mastering_luminance.max > creator->description.luminances.reference
          || creator->description.luminances.max > creator->description.luminances.reference;
      creator->descriptions.createDefined(resource, id, creator->description);
      wl_resource_destroy(resource);
    }

    void handleParametricSetTransferFunction(wl_client*, wl_resource* resource, uint32_t transferFunction) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (creator->transferFunctionSet) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "transfer function is already set"
        );
        return;
      }
      const uint32_t version = wl_resource_get_version(resource);
      const uint32_t canonicalTransferFunction = colorTransferFunctionFromWire(transferFunction, version);
      if (!wp_color_manager_v1_transfer_function_is_valid(transferFunction, version)
          || !std::ranges::contains(creator->supported.transferFunctions, canonicalTransferFunction)) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF, "unsupported transfer function"
        );
        return;
      }
      creator->description.data.tf_named = canonicalTransferFunction;
      if (!creator->description.customLuminances) {
        creator->description.luminances = defaultColorLuminances(canonicalTransferFunction);
      }
      creator->transferFunctionSet = true;
    }

    void handleParametricSetTransferPower(wl_client*, wl_resource* resource, uint32_t eexp) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (creator->transferFunctionSet) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "transfer function is already set"
        );
        return;
      }
      const float exponent = static_cast<float>(eexp) / 10000.0F;
      if (exponent < 1.0F || exponent > 10.0F) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF,
            "power transfer exponent must be within [1.0, 10.0]"
        );
        return;
      }
      creator->tfPower = exponent;
      if (!creator->description.customLuminances) {
        creator->description.luminances = defaultColorLuminances(creator->description.data.tf_named);
      }
      creator->transferFunctionSet = true;
    }

    void handleParametricSetPrimaries(wl_client*, wl_resource* resource, uint32_t namedPrimaries) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (creator->primariesSet) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "primaries are already set"
        );
        return;
      }
      if (!std::ranges::contains(creator->supported.primaries, namedPrimaries)) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_PRIMARIES_NAMED,
            "unsupported named primaries"
        );
        return;
      }
      creator->description.data.primaries_named = namedPrimaries;
      creator->primariesSet = true;
    }

    void handleParametricSetRawPrimaries(
        wl_client*, wl_resource* resource, int32_t redX, int32_t redY, int32_t greenX, int32_t greenY, int32_t blueX,
        int32_t blueY, int32_t whiteX, int32_t whiteY
    ) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (creator->primariesSet) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "primaries are already set"
        );
        return;
      }
      creator->description.customPrimaries = {
          .red = {decodeCoordinate(redX), decodeCoordinate(redY)},
          .green = {decodeCoordinate(greenX), decodeCoordinate(greenY)},
          .blue = {decodeCoordinate(blueX), decodeCoordinate(blueY)},
          .white = {decodeCoordinate(whiteX), decodeCoordinate(whiteY)},
      };
      creator->primariesSet = true;
    }

    void handleParametricSetLuminances(
        wl_client*, wl_resource* resource, uint32_t minimum, uint32_t maximum, uint32_t reference
    ) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (creator->description.customLuminances) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "luminances are already set"
        );
        return;
      }
      const float min = static_cast<float>(minimum) / 10000.0F;
      if (static_cast<float>(maximum) <= min || static_cast<float>(reference) <= min) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE,
            "maximum and reference luminance must exceed minimum luminance"
        );
        return;
      }
      creator->description.luminances = {
          .min = min,
          .max = static_cast<float>(maximum),
          .reference = static_cast<float>(reference),
      };
      creator->description.customLuminances = true;
    }

    void handleParametricSetMasteringPrimaries(
        wl_client*, wl_resource* resource, int32_t redX, int32_t redY, int32_t greenX, int32_t greenY, int32_t blueX,
        int32_t blueY, int32_t whiteX, int32_t whiteY
    ) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (creator->description.data.has_mastering_display_primaries) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET,
            "mastering display primaries are already set"
        );
        return;
      }
      creator->description.data.has_mastering_display_primaries = true;
      creator->description.data.mastering_display_primaries = {
          .red = {decodeCoordinate(redX), decodeCoordinate(redY)},
          .green = {decodeCoordinate(greenX), decodeCoordinate(greenY)},
          .blue = {decodeCoordinate(blueX), decodeCoordinate(blueY)},
          .white = {decodeCoordinate(whiteX), decodeCoordinate(whiteY)},
      };
    }

    void handleParametricSetMasteringLuminance(wl_client*, wl_resource* resource, uint32_t minimum, uint32_t maximum) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      if (creator->description.data.has_mastering_luminance) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "mastering luminance is already set"
        );
        return;
      }
      const float decodedMinimum = static_cast<float>(minimum) / 10000.0F;
      if (static_cast<float>(maximum) <= decodedMinimum) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE,
            "maximum mastering luminance must exceed minimum mastering luminance"
        );
        return;
      }
      creator->description.data.has_mastering_luminance = true;
      creator->description.data.mastering_luminance = {
          .min = decodedMinimum,
          .max = static_cast<float>(maximum),
      };
    }

    void handleParametricSetMaxCll(wl_client*, wl_resource* resource, uint32_t maxCll) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      creator->description.data.max_cll = maxCll;
    }

    void handleParametricSetMaxFall(wl_client*, wl_resource* resource, uint32_t maxFall) {
      auto* creator = static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
      creator->description.data.max_fall = maxFall;
    }

    void handleParametricCreatorResourceDestroy(wl_resource* resource) {
      delete static_cast<ParametricCreator*>(wl_resource_get_user_data(resource));
    }

    const struct wp_image_description_creator_params_v1_interface& parametricCreatorImplementation() {
      static const struct wp_image_description_creator_params_v1_interface implementation = {
          .create = handleParametricCreate,
          .set_tf_named = handleParametricSetTransferFunction,
          .set_tf_power = handleParametricSetTransferPower,
          .set_primaries_named = handleParametricSetPrimaries,
          .set_primaries = handleParametricSetRawPrimaries,
          .set_luminances = handleParametricSetLuminances,
          .set_mastering_display_primaries = handleParametricSetMasteringPrimaries,
          .set_mastering_luminance = handleParametricSetMasteringLuminance,
          .set_max_cll = handleParametricSetMaxCll,
          .set_max_fall = handleParametricSetMaxFall,
      };
      return implementation;
    }

  } // namespace

  SupportedColors SupportedColors::fromRenderer(wlr_renderer* renderer) {
    SupportedColors supported;
    size_t transferFunctionCount = 0;
    wp_color_manager_v1_transfer_function* transferFunctions =
        wlr_color_manager_v1_transfer_function_list_from_renderer(renderer, &transferFunctionCount);
    if (transferFunctions != nullptr) {
      supported.transferFunctions.assign(transferFunctions, transferFunctions + transferFunctionCount);
      std::free(transferFunctions);
    }
    size_t primariesCount = 0;
    wp_color_manager_v1_primaries* primaries =
        wlr_color_manager_v1_primaries_list_from_renderer(renderer, &primariesCount);
    if (primaries != nullptr) {
      supported.primaries.assign(primaries, primaries + primariesCount);
      std::free(primaries);
    }
    return supported;
  }

  void createParametricCreator(
      wl_resource* managerResource, uint32_t id, ImageDescriptions& descriptions, const SupportedColors& supported
  ) {
    wl_client* client = wl_resource_get_client(managerResource);
    wl_resource* resource = wl_resource_create(
        client, &wp_image_description_creator_params_v1_interface, wl_resource_get_version(managerResource), id
    );
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    auto* creator = new ParametricCreator{.descriptions = descriptions, .supported = supported, .description = {}};
    wl_resource_set_implementation(
        resource, &parametricCreatorImplementation(), creator, handleParametricCreatorResourceDestroy
    );
  }

} // namespace umbriel
