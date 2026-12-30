#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <wayland-server-core.h>

namespace umbriel {

  class ImageDescriptions;

  // Per-client ICC accounting. A budget outlives its client while payloads it was charged for are still alive.
  struct IccBudget {
    size_t creators = 0;
    size_t bytes = 0;
  };

  // The wp_image_description_creator_icc_v1 objects, and what each client's profiles may occupy.
  class IccCreators {
  public:
    // `descriptions` outlives every client.
    explicit IccCreators(ImageDescriptions& descriptions) : m_descriptions(descriptions) {}
    ~IccCreators();

    IccCreators(const IccCreators&) = delete;
    IccCreators& operator=(const IccCreators&) = delete;

    // Answers create_icc_creator.
    void create(wl_resource* managerResource, uint32_t id);

  private:
    // Goes away with the client, so a reused wl_client address starts empty instead of inheriting charges it never
    // made.
    struct Client {
      IccCreators* owner = nullptr;
      wl_client* client = nullptr;
      std::shared_ptr<IccBudget> budget;
      wl_listener destroy{};
    };
    static void onClientDestroy(wl_listener* listener, void* data);
    std::shared_ptr<IccBudget> budgetFor(wl_client* client);

    ImageDescriptions& m_descriptions;
    std::unordered_map<wl_client*, std::unique_ptr<Client>> m_clients;
  };

} // namespace umbriel
