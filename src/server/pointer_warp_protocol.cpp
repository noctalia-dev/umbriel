#include "server/pointer_warp_protocol.h"

#include "input/cursor.h"
#include "pointer-warp-v1-server-protocol.h"
#include "server/server.h"
#include "wlr.h"

#include <stdexcept>
#include <wayland-server-core.h>

namespace umbriel {
  namespace {
    void destroyResource(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

    void warpPointer(
        wl_client*, wl_resource* managerResource, wl_resource* surfaceResource, wl_resource* pointerResource,
        wl_fixed_t x, wl_fixed_t y, uint32_t serial
    ) {
      auto* server = static_cast<Server*>(wl_resource_get_user_data(managerResource));
      if (server == nullptr || server->cursor() == nullptr) {
        return;
      }
      wlr_surface* surface = wlr_surface_from_resource(surfaceResource);
      wlr_seat_client* seatClient = wlr_seat_client_from_pointer_resource(pointerResource);
      if (surface == nullptr || seatClient == nullptr) {
        return;
      }
      server->cursor()->warpPointerForClient(surface, seatClient, wl_fixed_to_double(x), wl_fixed_to_double(y), serial);
    }

    void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) {
      auto* server = static_cast<Server*>(data);
      wl_resource* resource = wl_resource_create(client, &wp_pointer_warp_v1_interface, version, id);
      if (resource == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }
      static const struct wp_pointer_warp_v1_interface implementation = {
          .destroy = destroyResource,
          .warp_pointer = warpPointer,
      };
      wl_resource_set_implementation(resource, &implementation, server, nullptr);
    }
  } // namespace

  PointerWarpProtocol::PointerWarpProtocol(Server& server) {
    m_global = wl_global_create(server.display(), &wp_pointer_warp_v1_interface, 1, &server, bindManager);
    if (m_global == nullptr) {
      throw std::runtime_error("failed to create pointer-warp protocol global");
    }
  }

  PointerWarpProtocol::~PointerWarpProtocol() {
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }
} // namespace umbriel
