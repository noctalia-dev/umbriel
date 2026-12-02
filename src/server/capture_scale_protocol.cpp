#include "server/capture_scale_protocol.h"

#include "server/server.h"
#include "view/view.h"

#include <memory>
#include <new>
#include <stdexcept>
#include <umbriel-capture-scale-v1-server-protocol.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>

namespace umbriel {
  namespace {
    struct CaptureScaleControl {
      View* view = nullptr;
      wl_client* client = nullptr;
      wlr_ext_foreign_toplevel_handle_v1* toplevel = nullptr;
      wl_resource* resource = nullptr;
      wl_listener toplevelDestroy{};
    };

    void destroyResource(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

    void destroyCaptureScaleControl(wl_resource* resource) {
      auto* control = static_cast<CaptureScaleControl*>(wl_resource_get_user_data(resource));
      if (control->toplevel != nullptr) {
        wl_list_remove(&control->toplevelDestroy.link);
      }
      if (control->view != nullptr) {
        control->view->removeCaptureScaleController(control->client);
      }
      delete control;
    }

    void onToplevelDestroy(wl_listener* listener, void*) {
      CaptureScaleControl* control;
      control = wl_container_of(listener, control, toplevelDestroy);
      wl_list_remove(&control->toplevelDestroy.link);
      control->toplevel = nullptr;
      control->view->removeCaptureScaleController(control->client);
      control->view = nullptr;
      umbriel_capture_scale_v1_send_closed(control->resource);
    }

    void setScale(wl_client*, wl_resource* resource, wl_fixed_t fixedFactor) {
      auto* control = static_cast<CaptureScaleControl*>(wl_resource_get_user_data(resource));
      const double factor = wl_fixed_to_double(fixedFactor);
      if (control->view == nullptr) {
        wl_resource_post_error(resource, UMBRIEL_CAPTURE_SCALE_V1_ERROR_TOPLEVEL_CLOSED, "the toplevel was destroyed");
        return;
      }
      if (factor < 0.0 || factor > 1.0) {
        wl_resource_post_error(
            resource, UMBRIEL_CAPTURE_SCALE_V1_ERROR_INVALID_FACTOR, "capture scale factor must be in [0, 1]"
        );
        return;
      }
      if (control->view->setCaptureScaleOverride(control->client, static_cast<float>(factor))) {
        return;
      }
      wl_resource_post_error(
          resource, UMBRIEL_CAPTURE_SCALE_V1_ERROR_SOURCE_ALREADY_REQUESTED,
          "capture scale must be configured before requesting the shared source"
      );
    }

    void getToplevelScale(
        wl_client* client, wl_resource* manager, uint32_t id, wl_resource* toplevelResource, wl_fixed_t initialFactor
    ) {
      const double factor = wl_fixed_to_double(initialFactor);
      if (factor < 0.0 || factor > 1.0) {
        wl_resource_post_error(
            manager, UMBRIEL_CAPTURE_SCALE_MANAGER_V1_ERROR_INVALID_FACTOR, "capture scale factor must be in [0, 1]"
        );
        return;
      }

      wlr_ext_foreign_toplevel_handle_v1* toplevel = wlr_ext_foreign_toplevel_handle_v1_from_resource(toplevelResource);
      auto* view = toplevel != nullptr ? static_cast<View*>(toplevel->data) : nullptr;
      if (view == nullptr || view->extForeignHandle() != toplevel) {
        wl_resource_post_error(
            manager, UMBRIEL_CAPTURE_SCALE_MANAGER_V1_ERROR_INVALID_TOPLEVEL, "invalid foreign toplevel handle"
        );
        return;
      }
      if (!view->prepareCaptureScaleClient(client, static_cast<float>(factor))) {
        wl_resource_post_error(
            manager, UMBRIEL_CAPTURE_SCALE_MANAGER_V1_ERROR_SOURCE_ALREADY_REQUESTED,
            "scale control must be created before requesting a window capture source"
        );
        return;
      }
      std::unique_ptr<CaptureScaleControl> control(new (std::nothrow) CaptureScaleControl{
          .view = view,
          .client = client,
          .toplevel = toplevel,
      });
      if (control == nullptr) {
        view->removeCaptureScaleController(client);
        wl_client_post_no_memory(client);
        return;
      }
      control->resource =
          wl_resource_create(client, &umbriel_capture_scale_v1_interface, wl_resource_get_version(manager), id);
      if (control->resource == nullptr) {
        view->removeCaptureScaleController(client);
        wl_client_post_no_memory(client);
        return;
      }
      static const struct umbriel_capture_scale_v1_interface implementation = {
          .destroy = destroyResource,
          .set_scale = setScale,
      };
      wl_resource_set_implementation(control->resource, &implementation, control.get(), destroyCaptureScaleControl);
      control->toplevelDestroy.notify = onToplevelDestroy;
      wl_signal_add(&toplevel->events.destroy, &control->toplevelDestroy);
      control.release();
    }

    void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) {
      auto* server = static_cast<Server*>(data);
      wl_resource* resource = wl_resource_create(client, &umbriel_capture_scale_manager_v1_interface, version, id);
      if (resource == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }
      static const struct umbriel_capture_scale_manager_v1_interface implementation = {
          .destroy = destroyResource,
          .get_toplevel_scale = getToplevelScale,
      };
      wl_resource_set_implementation(resource, &implementation, server, nullptr);
    }
  } // namespace

  CaptureScaleProtocol::CaptureScaleProtocol(Server& server) {
    m_global = wl_global_create(server.display(), &umbriel_capture_scale_manager_v1_interface, 1, &server, bindManager);
    if (m_global == nullptr) {
      throw std::runtime_error("failed to create capture-scale protocol global");
    }
  }

  CaptureScaleProtocol::~CaptureScaleProtocol() {
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
  }
} // namespace umbriel
