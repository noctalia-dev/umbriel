#include "output/icc_creator.h"

#include "color-management-v1-server-protocol.h"
#include "output/image_description.h"
#include "output/protocol_color_description.h"

#include <cerrno>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {

    // A client's outstanding ICC payload (bytes staged for set_icc_file plus
    // bytes retained on descriptions it created) is capped at one
    // protocol-maximum profile, with four concurrent creators. Both are needed:
    // neither bound alone stops create_icc_creator plus a sparse memfd from
    // growing the compositor by gigabytes. One 32 MB profile is the most any
    // client legitimately holds at once, and four creators bound object churn
    // and staging buffers while leaving headroom for a burst of small profiles.
    constexpr size_t kMaxIccBytesPerClient = kClientIccSizeLimit;
    constexpr size_t kMaxIccCreatorsPerClient = 4;

    // One staged or retained profile's charge. Released by its last owner: the
    // creator while the bytes are only staged, the payload store afterwards.
    // Holds the budget itself, not the client pointer, so a stale address
    // cannot charge a later client.
    struct IccCharge {
      IccCharge(std::shared_ptr<IccBudget> budget_, size_t bytes_) : budget(std::move(budget_)), bytes(bytes_) {
        budget->bytes += bytes;
      }
      ~IccCharge() { budget->bytes -= bytes; }
      IccCharge(const IccCharge&) = delete;
      IccCharge& operator=(const IccCharge&) = delete;
      IccCharge(IccCharge&&) = delete;
      IccCharge& operator=(IccCharge&&) = delete;
      std::shared_ptr<IccBudget> budget;
      size_t bytes = 0;
    };

    struct IccCreator {
      ImageDescriptions& descriptions;
      std::shared_ptr<IccBudget> budget;
      std::vector<uint8_t> iccBytes;
      // The staged charge; create() hands it to the payload store.
      std::shared_ptr<IccCharge> charge;
      bool iccSet = false;
      // An OS-level read failure rides to create() as
      // wp_image_description_v1.failed('operating_system') (set_icc_file's
      // contract), so it is remembered instead of posted immediately.
      bool readFailed = false;
    };

    void handleIccCreatorResourceDestroy(wl_resource* resource) {
      auto* creator = static_cast<IccCreator*>(wl_resource_get_user_data(resource));
      --creator->budget->creators;
      // Destroys a staged charge the payload store never took.
      delete creator;
    }

    void handleIccSetFile(wl_client*, wl_resource* resource, int32_t fd, uint32_t offset, uint32_t length) {
      auto* creator = static_cast<IccCreator*>(wl_resource_get_user_data(resource));
      // The fd is ours to close: libwayland hands received fds to the
      // implementation and never closes them.
      if (creator->iccSet) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_ICC_V1_ERROR_ALREADY_SET, "ICC file is already set"
        );
        close(fd);
        return;
      }
      // Request-contract errors are protocol errors by XML definition
      // (set_icc_file: bad_fd / bad_size / out_of_file / already_set). Profile
      // *content* problems deliberately are not: they ride create() to
      // wp_image_description_v1.failed with cause 'unsupported'.
      // The fd must be seekable, readable and a regular file: a directory fd
      // lseeks fine but cannot be read, and a special device is not a file
      // image, so both are request-contract violations (bad_fd).
      const int flags = fcntl(fd, F_GETFL);
      struct stat fdStat{};
      const bool regular = fstat(fd, &fdStat) == 0 && S_ISREG(fdStat.st_mode);
      const off_t fileSize = lseek(fd, 0, SEEK_END);
      if (flags < 0 || (flags & O_ACCMODE) == O_WRONLY || fileSize < 0 || !regular) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_ICC_V1_ERROR_BAD_FD,
            "ICC profile fd is not a seekable, readable regular file"
        );
        close(fd);
        return;
      }
      if (length == 0 || length > kClientIccSizeLimit) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_ICC_V1_ERROR_BAD_SIZE, "ICC profile length must be within (0, 32 MB]"
        );
        close(fd);
        return;
      }
      if (static_cast<uint64_t>(offset) + length > static_cast<uint64_t>(fileSize)) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_ICC_V1_ERROR_OUT_OF_FILE, "ICC profile range exceeds the file size"
        );
        close(fd);
        return;
      }
      // Every refusal above is a request-contract protocol error; past them the
      // profile counts as set even if the read below fails, because create()
      // must answer a read failure with 'operating_system', not incomplete_set.
      const size_t outstanding = creator->budget->bytes;
      if (outstanding + length > kMaxIccBytesPerClient) {
        // bad_size is the enum's "too much data" contract. The XML scopes it
        // to the 32 MB per-file ceiling; the same refusal covers the per-client
        // budget, before any allocation, because that budget is what bounds the
        // compositor's memory against staged and retained profiles.
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_ICC_V1_ERROR_BAD_SIZE,
            "the client's outstanding ICC profiles exceed the 32 MB budget"
        );
        close(fd);
        return;
      }
      creator->iccSet = true;
      std::vector<uint8_t> bytes(length);
      size_t totalRead = 0;
      if (lseek(fd, offset, SEEK_SET) < 0) {
        creator->readFailed = true;
      }
      while (!creator->readFailed && totalRead < bytes.size()) {
        const ssize_t count = ::read(fd, bytes.data() + totalRead, bytes.size() - totalRead);
        if (count < 0 && errno == EINTR) {
          continue;
        }
        if (count <= 0) {
          creator->readFailed = true;
          break;
        }
        totalRead += static_cast<size_t>(count);
      }
      close(fd);
      if (!creator->readFailed) {
        creator->iccBytes = std::move(bytes);
        // Charge the staged bytes now; the charge moves into the payload store
        // at create(), so the budget is held for as long as the bytes live.
        creator->charge = std::make_shared<IccCharge>(creator->budget, creator->iccBytes.size());
      }
    }

    void handleIccCreate(wl_client*, wl_resource* resource, uint32_t id) {
      auto* creator = static_cast<IccCreator*>(wl_resource_get_user_data(resource));
      if (!creator->iccSet) {
        wl_resource_post_error(
            resource, WP_IMAGE_DESCRIPTION_CREATOR_ICC_V1_ERROR_INCOMPLETE_SET, "ICC file is required"
        );
        return;
      }
      if (creator->readFailed) {
        // "If reading the data fails due to an error independent of the
        // client" (set_icc_file): a failed event, not a protocol error.
        ImageDescriptions::createFailed(
            resource, id, WP_IMAGE_DESCRIPTION_V1_CAUSE_OPERATING_SYSTEM, "the ICC profile could not be read"
        );
        wl_resource_destroy(resource);
        return;
      }
      // The payload store inherits the staged charge: the budget is released
      // when the last copy of the bytes dies (surface states and cached
      // commits copy the store), not when this resource does. If the profile is
      // rejected, the release closure dies with the call and the charge drops
      // here.
      ClientIccDescription result =
          clientIccDescription(creator->iccBytes, [charge = std::move(creator->charge)] { (void)charge; });
      if (result.description
          && result.description->data.primaries_named == 0
          && !renderablePrimaries(result.description->customPrimaries)) {
        result.description.reset();
        result.error = "unsupported color primaries";
      }
      if (!result.description) {
        // Unknown version, wrong class, LUT-based or truncated profiles: all
        // take the graceful path (set_icc_file: "Violating these requirements
        // will not result in a protocol error, but will eventually send the
        // wp_image_description_v1.failed event ... with the 'unsupported'
        // cause"), with information unavailable afterwards.
        ImageDescriptions::createFailed(resource, id, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED, result.error.c_str());
        wl_resource_destroy(resource);
        return;
      }
      // The create contract forbids get_information on the resulting object
      // ("does not allow get_information request"), matching the parametric
      // creators; the client's bytes stay on the description for identity and
      // change detection only. The info-side icc_file mandate applies to
      // descriptions that do allow get_information (output/preferred).
      creator->descriptions.createDefined(resource, id, *result.description);
      wl_resource_destroy(resource);
    }

    const struct wp_image_description_creator_icc_v1_interface& iccCreatorImplementation() {
      static const struct wp_image_description_creator_icc_v1_interface implementation = {
          .create = handleIccCreate,
          .set_icc_file = handleIccSetFile,
      };
      return implementation;
    }

  } // namespace

  IccCreators::~IccCreators() {
    for (const auto& entry : m_clients) {
      wl_list_remove(&entry.second->destroy.link);
    }
  }

  void IccCreators::create(wl_resource* managerResource, uint32_t id) {
#if !UMBRIEL_HAS_LCMS2
    // feature.icc_v2_v4 is advertised only with lcms2, and the XML pairs that
    // advertisement with this request, so an unadvertised request owes its
    // own error instead of a creator no profile can satisfy.
    (void)id;
    wl_resource_post_error(
        managerResource, WP_COLOR_MANAGER_V1_ERROR_UNSUPPORTED_FEATURE,
        "ICC profiles are unsupported (built without lcms2)"
    );
#else
    wl_client* client = wl_resource_get_client(managerResource);
    std::shared_ptr<IccBudget> budget = budgetFor(client);
    if (budget->creators >= kMaxIccCreatorsPerClient) {
      // The error enum has no resource-limit entry, so the closest defined
      // contract is this request's own "not supported" error; any protocol
      // error disconnects the client, which is the sanction for trying to
      // stage more concurrent profiles than the budget admits.
      wl_resource_post_error(
          managerResource, WP_COLOR_MANAGER_V1_ERROR_UNSUPPORTED_FEATURE, "too many concurrent ICC creators"
      );
      return;
    }
    wl_resource* resource = wl_resource_create(
        client, &wp_image_description_creator_icc_v1_interface, wl_resource_get_version(managerResource), id
    );
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    ++budget->creators;
    auto* creator = new IccCreator{
        .descriptions = m_descriptions,
        .budget = std::move(budget),
        .iccBytes = {},
        .charge = nullptr,
    };
    wl_resource_set_implementation(resource, &iccCreatorImplementation(), creator, handleIccCreatorResourceDestroy);
#endif
  }

  std::shared_ptr<IccBudget> IccCreators::budgetFor(wl_client* client) {
    if (const auto found = m_clients.find(client); found != m_clients.end()) {
      return found->second->budget;
    }
    auto entry = std::make_unique<Client>();
    entry->owner = this;
    entry->client = client;
    entry->budget = std::make_shared<IccBudget>();
    entry->destroy.notify = onClientDestroy;
    wl_client_add_destroy_listener(client, &entry->destroy);
    return m_clients.emplace(client, std::move(entry)).first->second->budget;
  }

  void IccCreators::onClientDestroy(wl_listener* listener, void* /*data*/) {
    Client* entry = nullptr;
    entry = wl_container_of(listener, entry, destroy);
    wl_list_remove(&entry->destroy.link);
    entry->owner->m_clients.erase(entry->client);
  }

} // namespace umbriel
