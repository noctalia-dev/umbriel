#pragma once

#include <cstdint>

struct wl_resource;

namespace umbriel {

  struct ColorDescription;

  // The wp_image_description_v1 objects handed to clients, and the identities that tell their descriptions apart.
  class ImageDescriptions {
  public:
    // Never zero.
    uint64_t nextIdentity() { return ++m_lastIdentity; }

    // Answers `parent`'s request for a description the client itself defined. Its information stays unavailable.
    void createDefined(wl_resource* parent, uint32_t id, const ColorDescription& description);
    // Answers with a description the compositor advertises. Answers for one description record share its identity.
    static void
    createAdvertised(wl_resource* parent, uint32_t id, const ColorDescription& description, uint64_t identity);
    static void createFailed(wl_resource* parent, uint32_t id, uint32_t cause, const char* message);

    // Null when `resource` failed and never became ready.
    static const ColorDescription* find(wl_resource* resource);

  private:
    uint64_t m_lastIdentity = 0;
  };

} // namespace umbriel
