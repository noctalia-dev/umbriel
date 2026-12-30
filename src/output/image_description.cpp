#include "output/image_description.h"

#include "color-management-v1-server-protocol.h"
#include "core/log.h"
#include "output/protocol_color_description.h"
#include "wlr.h"

#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace umbriel {

  namespace {

    constexpr Logger kLog("color");

    struct ImageDescription {
      ColorDescription description;
      bool informationAllowed = false;
    };

    int32_t encodeCoordinate(float value) { return static_cast<int32_t>(std::lround(value * 1'000'000.0F)); }

    // get_information's icc_file contract (color-management-v1.xml,
    // wp_image_description_info_v1.icc_file): a read-only fd that exposes
    // exactly the profile bytes from offset 0 plus the size in bytes ("Offset
    // always 0, compositor must not expose unnecessary data"). A sealed memfd
    // is that fd. libwayland dups descriptors while marshalling an fd argument
    // and closes only that dup after the send, so the caller keeps ownership
    // of `fd` and must close it; one memfd and one profile copy leak per
    // get_information otherwise.
    //
    // The XML says an info object for a description with a profile "must send
    // the icc_file event". When the memfd cannot be produced, the event is
    // deliberately omitted rather than dropping the whole information batch or
    // failing the client, and every such failure is logged here so the
    // deviation is observable.
    void sendIccFile(wl_resource* information, const std::vector<uint8_t>& profile) {
      if (profile.empty()) {
        kLog.warn("cannot advertise the ICC profile (no profile bytes)");
        return;
      }
      int fd = memfd_create("umbriel-icc-profile", MFD_CLOEXEC | MFD_ALLOW_SEALING);
      if (fd < 0) {
        kLog.warn("cannot advertise the ICC profile (memfd_create failed)");
        return;
      }
      size_t written = 0;
      while (written < profile.size()) {
        const ssize_t count = write(fd, profile.data() + written, profile.size() - written);
        if (count < 0 && errno == EINTR) {
          continue;
        }
        if (count <= 0) {
          kLog.warn("cannot advertise the ICC profile (memfd write failed)");
          close(fd);
          return;
        }
        written += static_cast<size_t>(count);
      }
      if (lseek(fd, 0, SEEK_SET) < 0) {
        kLog.warn("cannot advertise the ICC profile (memfd rewind failed)");
        close(fd);
        return;
      }
      // The protocol's fd is read-only: sealing out writes and growth keeps
      // the client's view of the profile immutable. Best-effort: a failed
      // seal leaves only the client able to scribble on its own private copy.
      if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE) < 0) {
        kLog.warn("the advertised ICC memfd could not be sealed read-only");
      }
      wp_image_description_info_v1_send_icc_file(information, fd, static_cast<uint32_t>(profile.size()));
      close(fd);
    }

    void sendPrimaries(wl_resource* information, const wlr_color_primaries& primaries) {
      wp_image_description_info_v1_send_primaries(
          information, encodeCoordinate(primaries.red.x), encodeCoordinate(primaries.red.y),
          encodeCoordinate(primaries.green.x), encodeCoordinate(primaries.green.y), encodeCoordinate(primaries.blue.x),
          encodeCoordinate(primaries.blue.y), encodeCoordinate(primaries.white.x), encodeCoordinate(primaries.white.y)
      );
    }

    void sendTargetPrimaries(wl_resource* information, const wlr_color_primaries& primaries) {
      wp_image_description_info_v1_send_target_primaries(
          information, encodeCoordinate(primaries.red.x), encodeCoordinate(primaries.red.y),
          encodeCoordinate(primaries.green.x), encodeCoordinate(primaries.green.y), encodeCoordinate(primaries.blue.x),
          encodeCoordinate(primaries.blue.y), encodeCoordinate(primaries.white.x), encodeCoordinate(primaries.white.y)
      );
    }

    void handleImageDescriptionGetInformation(wl_client* client, wl_resource* resource, uint32_t id) {
      auto* imageDescription = static_cast<ImageDescription*>(wl_resource_get_user_data(resource));
      if (imageDescription == nullptr) {
        wl_resource_post_error(resource, WP_IMAGE_DESCRIPTION_V1_ERROR_NOT_READY, "image description is not ready");
        return;
      }
      if (!imageDescription->informationAllowed) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_V1_ERROR_NO_INFORMATION, "image description information is unavailable"
        );
        return;
      }

      wl_resource* information =
          wl_resource_create(client, &wp_image_description_info_v1_interface, wl_resource_get_version(resource), id);
      if (information == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }

      const ColorDescription& description = imageDescription->description;
      if (description.iccOnly) {
        sendIccFile(information, *description.iccProfile);
        wp_image_description_info_v1_send_done(information);
        wl_resource_destroy(information);
        return;
      }
      wlr_color_primaries primaryCoordinates = description.customPrimaries;
      if (description.data.primaries_named != 0) {
        wlr_color_primaries_from_named(
            &primaryCoordinates,
            wlr_color_manager_v1_primaries_to_wlr(
                static_cast<wp_color_manager_v1_primaries>(description.data.primaries_named)
            )
        );
        wp_image_description_info_v1_send_primaries_named(information, description.data.primaries_named);
      }
      sendPrimaries(information, primaryCoordinates);
      if (description.data.tf_named != 0) {
        wp_image_description_info_v1_send_tf_named(
            information, colorTransferFunctionToWire(description.data.tf_named, wl_resource_get_version(information))
        );
      } else if (description.tfPower > 0.0F) {
        wp_image_description_info_v1_send_tf_power(
            information, static_cast<uint32_t>(std::lround(description.tfPower * 10000.0F))
        );
      }
      wp_image_description_info_v1_send_luminances(
          information, static_cast<uint32_t>(std::lround(description.luminances.min * 10000.0F)),
          static_cast<uint32_t>(std::lround(description.luminances.max)),
          static_cast<uint32_t>(std::lround(description.luminances.reference))
      );
      sendTargetPrimaries(
          information,
          description.data.has_mastering_display_primaries ? description.data.mastering_display_primaries
                                                           : primaryCoordinates
      );
      wp_image_description_info_v1_send_target_luminance(
          information,
          static_cast<uint32_t>(std::lround(
              (description.data.has_mastering_luminance ? description.data.mastering_luminance.min
                                                        : description.luminances.min)
              * 10000.0F
          )),
          static_cast<uint32_t>(std::lround(
              description.data.has_mastering_luminance ? description.data.mastering_luminance.max
                                                       : description.luminances.max
          ))
      );
      if (description.data.max_cll != 0) {
        wp_image_description_info_v1_send_target_max_cll(information, description.data.max_cll);
      }
      if (description.data.max_fall != 0) {
        wp_image_description_info_v1_send_target_max_fall(information, description.data.max_fall);
      }
      if (description.iccProfile != nullptr) {
        sendIccFile(information, *description.iccProfile);
      }
      wp_image_description_info_v1_send_done(information);
      wl_resource_destroy(information);
    }

    void handleImageDescriptionResourceDestroy(wl_resource* resource) {
      delete static_cast<ImageDescription*>(wl_resource_get_user_data(resource));
    }

    const struct wp_image_description_v1_interface& imageDescriptionImplementation() {
      static const struct wp_image_description_v1_interface implementation = {
          .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
          .get_information = handleImageDescriptionGetInformation,
      };
      return implementation;
    }

    void sendReady(wl_resource* resource, uint64_t identity) {
      if (wl_resource_get_version(resource) >= WP_IMAGE_DESCRIPTION_V1_READY2_SINCE_VERSION) {
        wp_image_description_v1_send_ready2(
            resource, static_cast<uint32_t>(identity >> 32), static_cast<uint32_t>(identity)
        );
      } else {
        wp_image_description_v1_send_ready(resource, static_cast<uint32_t>(identity));
      }
    }

    void createReady(
        wl_resource* parent, uint32_t id, const ColorDescription& description, bool informationAllowed,
        uint64_t identity
    ) {
      // tf_named == 0 stays reserved for a description with no transfer
      // characteristic to version-gate.
      const uint32_t version = wl_resource_get_version(parent);
      if (description.data.tf_named != 0
          && !wp_color_manager_v1_transfer_function_is_valid(
              colorTransferFunctionToWire(description.data.tf_named, version), version
          )) {
        ImageDescriptions::createFailed(
            parent, id, WP_IMAGE_DESCRIPTION_V1_CAUSE_LOW_VERSION, "transfer function requires a newer protocol version"
        );
        return;
      }
      wl_resource* resource = wl_resource_create(
          wl_resource_get_client(parent), &wp_image_description_v1_interface, wl_resource_get_version(parent), id
      );
      if (resource == nullptr) {
        wl_resource_post_no_memory(parent);
        return;
      }
      wl_resource_set_implementation(
          resource, &imageDescriptionImplementation(),
          new ImageDescription{.description = description, .informationAllowed = informationAllowed},
          handleImageDescriptionResourceDestroy
      );
      sendReady(resource, identity);
    }

  } // namespace

  void ImageDescriptions::createDefined(wl_resource* parent, uint32_t id, const ColorDescription& description) {
    createReady(parent, id, description, false, nextIdentity());
  }

  void ImageDescriptions::createAdvertised(
      wl_resource* parent, uint32_t id, const ColorDescription& description, uint64_t identity
  ) {
    createReady(parent, id, description, true, identity);
  }

  void ImageDescriptions::createFailed(wl_resource* parent, uint32_t id, uint32_t cause, const char* message) {
    wl_resource* resource = wl_resource_create(
        wl_resource_get_client(parent), &wp_image_description_v1_interface, wl_resource_get_version(parent), id
    );
    if (resource == nullptr) {
      wl_resource_post_no_memory(parent);
      return;
    }
    wl_resource_set_implementation(resource, &imageDescriptionImplementation(), nullptr, nullptr);
    wp_image_description_v1_send_failed(resource, cause, message);
  }

  const ColorDescription* ImageDescriptions::find(wl_resource* resource) {
    if (!wl_resource_instance_of(resource, &wp_image_description_v1_interface, &imageDescriptionImplementation())) {
      return nullptr;
    }
    const auto* imageDescription = static_cast<ImageDescription*>(wl_resource_get_user_data(resource));
    return imageDescription != nullptr ? &imageDescription->description : nullptr;
  }

} // namespace umbriel
