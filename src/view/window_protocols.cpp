#include "view/window_protocols.h"

#include "view/popup.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"

#include <array>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace umbriel {

  namespace {

    struct XdgDecorationWatch {
      wlr_xdg_toplevel_decoration_v1* decoration = nullptr;
      wl_listener requestMode{};
      wl_listener destroy{};
    };

    void applyXdgDecoration(wlr_xdg_toplevel_decoration_v1* decoration) {
      if (decoration->toplevel == nullptr) {
        return;
      }
      if (View* view = View::fromSurface(decoration->toplevel->base->surface)) {
        view->chrome().setXdgDecoration(decoration);
      }
    }

    void onDecorationRequestMode(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, requestMode);
      applyXdgDecoration(watch->decoration);
    }

    void onDecorationDestroy(wl_listener* listener, void* /*data*/) {
      XdgDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (watch->decoration != nullptr) {
        if (watch->decoration->toplevel != nullptr && watch->decoration->toplevel->base != nullptr) {
          if (View* view = View::fromSurface(watch->decoration->toplevel->base->surface)) {
            view->chrome().setXdgDecoration(nullptr);
          }
        }
        watch->decoration->data = nullptr;
      }
      wl_list_remove(&watch->requestMode.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

    struct LegacyDecorationWatch {
      wlr_server_decoration* decoration = nullptr;
      wl_listener mode{};
      wl_listener destroy{};
    };

    void applyLegacyDecorationMode(wlr_server_decoration* decoration) {
      if (View* view = View::fromSurface(decoration->surface)) {
        view->chrome().setLegacyPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
      }
    }

    void onLegacyDecorationMode(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, mode);
      applyLegacyDecorationMode(watch->decoration);
    }

    void onLegacyDecorationDestroy(wl_listener* listener, void*) {
      LegacyDecorationWatch* watch;
      watch = wl_container_of(listener, watch, destroy);
      if (View* view = View::fromSurface(watch->decoration->surface)) {
        view->chrome().setLegacyPreference(std::nullopt);
      }
      wl_list_remove(&watch->mode.link);
      wl_list_remove(&watch->destroy.link);
      delete watch;
    }

  } // namespace

  WindowProtocols::WindowProtocols(
      wl_display* display, ViewRegistry& registry, const PopupServices& popups, Hooks hooks
  )
      : m_registry(registry), m_popups(popups), m_hooks(std::move(hooks)) {
    m_logger = wl_display_add_protocol_logger(display, onProtocolMessage, this);
    if (m_logger == nullptr) {
      throw std::runtime_error("failed to register Wayland protocol logger");
    }

    // Version 6 adds the suspended state hidden tabs are given. The window-manager capabilities version 5 sends default
    // to every capability, which is what a client assumed before, so no client sees a change in what it may ask for.
    m_shell = wlr_xdg_shell_create(display, 6);
    m_newToplevel.notify = onNewToplevel;
    wl_signal_add(&m_shell->events.new_toplevel, &m_newToplevel);
    m_newPopup.notify = onNewPopup;
    wl_signal_add(&m_shell->events.new_popup, &m_newPopup);

    wlr_xdg_foreign_registry* foreignRegistry = wlr_xdg_foreign_registry_create(display);
    if (foreignRegistry == nullptr) {
      throw std::runtime_error("failed to create xdg-foreign registry");
    }
    if (wlr_xdg_foreign_v2_create(display, foreignRegistry) == nullptr) {
      throw std::runtime_error("failed to create xdg-foreign global");
    }
    wlr_xdg_wm_dialog_v1* dialogManager = wlr_xdg_wm_dialog_v1_create(display, 1);
    if (dialogManager == nullptr) {
      throw std::runtime_error("failed to create xdg-dialog global");
    }
    m_newDialog.notify = onNewDialog;
    wl_signal_add(&dialogManager->events.new_dialog, &m_newDialog);

    wlr_xdg_toplevel_tag_manager_v1* tagManager = wlr_xdg_toplevel_tag_manager_v1_create(display, 1);
    if (tagManager == nullptr) {
      throw std::runtime_error("failed to create XDG toplevel tag manager");
    }
    m_setTag.notify = onSetTag;
    wl_signal_add(&tagManager->events.set_tag, &m_setTag);

    wlr_xdg_toplevel_icon_manager_v1* iconManager = wlr_xdg_toplevel_icon_manager_v1_create(display, 1);
    if (iconManager == nullptr) {
      throw std::runtime_error("failed to create XDG toplevel icon manager");
    }
    std::array<int, 8> preferredIconSizes = {16, 24, 32, 48, 64, 96, 128, 256};
    wlr_xdg_toplevel_icon_manager_v1_set_sizes(iconManager, preferredIconSizes.data(), preferredIconSizes.size());
    m_setIcon.notify = onSetIcon;
    wl_signal_add(&iconManager->events.set_icon, &m_setIcon);

    wlr_xdg_decoration_manager_v1* decorationManager = wlr_xdg_decoration_manager_v1_create(display);
    m_newDecoration.notify = onNewDecoration;
    wl_signal_add(&decorationManager->events.new_toplevel_decoration, &m_newDecoration);

    m_legacyDecorations = wlr_server_decoration_manager_create(display);
    m_newLegacyDecoration.notify = onNewLegacyDecoration;
    wl_signal_add(&m_legacyDecorations->events.new_decoration, &m_newLegacyDecoration);
    wlr_server_decoration_manager_set_default_mode(m_legacyDecorations, WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
  }

  void WindowProtocols::disconnect() {
    wl_protocol_logger_destroy(m_logger);
    m_logger = nullptr;
    wl_list_remove(&m_newToplevel.link);
    wl_list_remove(&m_setIcon.link);
    wl_list_remove(&m_setTag.link);
    wl_list_remove(&m_newDialog.link);
    wl_list_remove(&m_newPopup.link);
    wl_list_remove(&m_newDecoration.link);
    wl_list_remove(&m_newLegacyDecoration.link);
  }

  void WindowProtocols::onProtocolMessage(
      void* data, wl_protocol_logger_type direction, const wl_protocol_logger_message* message
  ) {
    if (direction != WL_PROTOCOL_LOGGER_REQUEST
        || message == nullptr
        || message->resource == nullptr
        || message->message == nullptr
        || message->arguments_count != 1
        || message->arguments == nullptr) {
      return;
    }
    const char* resourceClass = wl_resource_get_class(message->resource);
    if (resourceClass == nullptr
        || std::string_view(resourceClass) != "xdg_toplevel"
        || std::string_view(message->message->name) != "set_parent") {
      return;
    }

    auto* self = static_cast<WindowProtocols*>(data);
    wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_from_resource(message->resource);
    if (View* view = self->m_registry.withToplevel(toplevel)) {
      // wlroots has not handled the request yet, so the raw nullable object is
      // still available even when its toplevel has not mapped.
      view->opening().recordParentRequest(message->arguments[0].o != nullptr);
    }
  }

  void WindowProtocols::onNewToplevel(wl_listener* listener, void* data) {
    WindowProtocols* self;
    self = wl_container_of(listener, self, m_newToplevel);
    View& view = self->m_hooks.toplevelCreated(static_cast<wlr_xdg_toplevel*>(data));
    wlr_server_decoration* decoration = nullptr;
    wl_list_for_each(decoration, &self->m_legacyDecorations->decorations, link) {
      if (decoration->surface == view.role().surface()) {
        view.chrome().setLegacyPreference(decoration->mode == WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
        break;
      }
    }
  }

  void WindowProtocols::onSetIcon(wl_listener* listener, void* data) {
    WindowProtocols* self;
    self = wl_container_of(listener, self, m_setIcon);
    const auto* event = static_cast<wlr_xdg_toplevel_icon_manager_v1_set_icon_event*>(data);
    if (View* view = self->m_registry.withToplevel(event->toplevel)) {
      view->icon().stage(event->icon);
    }
  }

  void WindowProtocols::onSetTag(wl_listener* listener, void* data) {
    WindowProtocols* self;
    self = wl_container_of(listener, self, m_setTag);
    const auto* event = static_cast<wlr_xdg_toplevel_tag_manager_v1_set_tag_event*>(data);
    if (View* view = self->m_registry.withToplevel(event->toplevel)) {
      view->setXdgTag(event->tag != nullptr ? event->tag : "");
    }
  }

  void WindowProtocols::onNewDialog(wl_listener* /*listener*/, void* data) {
    auto* dialog = static_cast<wlr_xdg_dialog_v1*>(data);
    if (View* view = View::fromSurface(dialog->xdg_toplevel->base->surface)) {
      view->attachment().setDialog(dialog);
    }
  }

  bool WindowProtocols::popupGrabs(const wlr_seat* seat) const {
    wlr_xdg_popup_grab* grab = nullptr;
    wl_list_for_each(grab, &m_shell->popup_grabs, link) {
      if (grab->seat == seat
          && seat->pointer_state.grab == &grab->pointer_grab
          && seat->keyboard_state.grab == &grab->keyboard_grab) {
        return true;
      }
    }
    return false;
  }

  void WindowProtocols::onNewPopup(wl_listener* listener, void* data) {
    WindowProtocols* self;
    self = wl_container_of(listener, self, m_newPopup);
    auto* popup = static_cast<wlr_xdg_popup*>(data);
    // Layer-shell popups (and any popup without a parent yet) are handled
    // elsewhere; parent can be null when xdg_shell emits new_popup.
    if (popup->parent == nullptr || wlr_xdg_surface_try_from_wlr_surface(popup->parent) == nullptr) {
      return;
    }
    View* owner = View::fromSurface(popup->parent);
    new Popup(popup, nullptr, owner != nullptr ? owner->capture().tree() : nullptr, self->m_popups);
  }

  void WindowProtocols::onNewDecoration(wl_listener* /*listener*/, void* data) {
    auto* decoration = static_cast<wlr_xdg_toplevel_decoration_v1*>(data);
    auto* watch = new XdgDecorationWatch{.decoration = decoration};
    decoration->data = watch;
    watch->requestMode.notify = onDecorationRequestMode;
    wl_signal_add(&decoration->events.request_mode, &watch->requestMode);
    watch->destroy.notify = onDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyXdgDecoration(decoration);
  }

  void WindowProtocols::onNewLegacyDecoration(wl_listener* /*listener*/, void* data) {
    auto* decoration = static_cast<wlr_server_decoration*>(data);
    auto* watch = new LegacyDecorationWatch{.decoration = decoration};
    watch->mode.notify = onLegacyDecorationMode;
    wl_signal_add(&decoration->events.mode, &watch->mode);
    watch->destroy.notify = onLegacyDecorationDestroy;
    wl_signal_add(&decoration->events.destroy, &watch->destroy);
    applyLegacyDecorationMode(decoration);
  }

} // namespace umbriel
