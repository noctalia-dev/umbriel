#include "server/toplevel_icon_protocol.h"

#include "server/server.h"
#include "view/view.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <stdexcept>
#include <umbriel-toplevel-icon-v1-server-protocol.h>
#include <unistd.h>
#include <vector>
#include <wayland-server-core.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>

namespace umbriel {

  struct ToplevelIconProtocol::State {
    Server* server = nullptr;
    struct Observer {
      State* state = nullptr;
      const View* view = nullptr;
      wlr_ext_foreign_toplevel_handle_v1* toplevel = nullptr;
      wl_resource* resource = nullptr;
      wl_listener toplevelDestroy{};
    };
    std::vector<Observer*> observers;
  };

  namespace {
    using State = ToplevelIconProtocol::State;
    using Observer = State::Observer;

    void destroyResource(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

    void sendMetadata(wl_resource* resource, const View& view) {
      umbriel_toplevel_icon_v1_send_name(resource, view.iconName().c_str());
      if (const auto info = view.iconBufferInfo(); info.has_value()) {
        umbriel_toplevel_icon_v1_send_buffer_info(resource, info->width, info->height, info->scale, info->format);
      } else {
        umbriel_toplevel_icon_v1_send_buffer_info(resource, 0, 0, 0, 0);
      }
      umbriel_toplevel_icon_v1_send_done(resource);
    }

    void destroyObserver(wl_resource* resource) {
      auto* observer = static_cast<Observer*>(wl_resource_get_user_data(resource));
      if (observer->toplevel != nullptr) {
        wl_list_remove(&observer->toplevelDestroy.link);
      }
      if (observer->state != nullptr) {
        std::erase(observer->state->observers, observer);
      }
      delete observer;
    }

    void onToplevelDestroy(wl_listener* listener, void*) {
      Observer* observer;
      observer = wl_container_of(listener, observer, toplevelDestroy);
      wl_list_remove(&observer->toplevelDestroy.link);
      observer->toplevel = nullptr;
      observer->view = nullptr;
      umbriel_toplevel_icon_v1_send_closed(observer->resource);
    }

    void requestPixels(wl_client*, wl_resource* resource) {
      auto* observer = static_cast<Observer*>(wl_resource_get_user_data(resource));
      if (observer->view == nullptr) {
        umbriel_toplevel_icon_v1_send_pixels_failed(resource);
        return;
      }
      const auto shm = observer->view->exportIconShm();
      if (!shm.has_value()) {
        umbriel_toplevel_icon_v1_send_pixels_failed(resource);
        return;
      }
      umbriel_toplevel_icon_v1_send_pixels(resource, shm->fd, shm->width, shm->height, shm->stride, shm->format);
      ::close(shm->fd);
    }

    void getToplevelIcon(wl_client* client, wl_resource* manager, uint32_t id, wl_resource* toplevelResource) {
      auto* state = static_cast<State*>(wl_resource_get_user_data(manager));
      wlr_ext_foreign_toplevel_handle_v1* toplevel = wlr_ext_foreign_toplevel_handle_v1_from_resource(toplevelResource);
      auto* view = toplevel != nullptr ? static_cast<View*>(toplevel->data) : nullptr;
      const bool valid = view != nullptr && view->extForeignHandle() == toplevel;

      std::unique_ptr<Observer> observer(new (std::nothrow) Observer{
          .state = valid ? state : nullptr,
          .view = valid ? view : nullptr,
          .toplevel = valid ? toplevel : nullptr,
          .resource = nullptr,
          .toplevelDestroy = {},
      });
      if (observer == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }
      observer->resource =
          wl_resource_create(client, &umbriel_toplevel_icon_v1_interface, wl_resource_get_version(manager), id);
      if (observer->resource == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }
      static const struct umbriel_toplevel_icon_v1_interface implementation = {
          .destroy = destroyResource,
          .request_pixels = requestPixels,
      };
      wl_resource_set_implementation(observer->resource, &implementation, observer.get(), destroyObserver);
      Observer* raw = observer.release();
      if (!valid) {
        umbriel_toplevel_icon_v1_send_closed(raw->resource);
        return;
      }
      raw->toplevelDestroy.notify = onToplevelDestroy;
      wl_signal_add(&toplevel->events.destroy, &raw->toplevelDestroy);
      state->observers.push_back(raw);
      sendMetadata(raw->resource, *view);
    }

    void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) {
      auto* state = static_cast<State*>(data);
      wl_resource* resource = wl_resource_create(client, &umbriel_toplevel_icon_manager_v1_interface, version, id);
      if (resource == nullptr) {
        wl_client_post_no_memory(client);
        return;
      }
      static const struct umbriel_toplevel_icon_manager_v1_interface implementation = {
          .destroy = destroyResource,
          .get_toplevel_icon = getToplevelIcon,
      };
      wl_resource_set_implementation(resource, &implementation, state, nullptr);
    }
  } // namespace

  ToplevelIconProtocol::ToplevelIconProtocol(Server& server) : m_state(new State{.server = &server, .observers = {}}) {
    m_global = wl_global_create(server.display(), &umbriel_toplevel_icon_manager_v1_interface, 1, m_state, bindManager);
    if (m_global == nullptr) {
      delete m_state;
      m_state = nullptr;
      throw std::runtime_error("failed to create toplevel-icon protocol global");
    }
  }

  ToplevelIconProtocol::~ToplevelIconProtocol() {
    if (m_state != nullptr) {
      for (Observer* observer : m_state->observers) {
        observer->state = nullptr;
      }
      m_state->observers.clear();
    }
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
    }
    delete m_state;
  }

  void ToplevelIconProtocol::notifyViewIconChanged(const View& view) {
    if (m_state == nullptr) {
      return;
    }
    for (Observer* observer : m_state->observers) {
      if (observer->view == &view) {
        sendMetadata(observer->resource, view);
      }
    }
  }
} // namespace umbriel
