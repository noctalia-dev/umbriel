#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/log.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "layer/layer_surface.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/client_frames.h"
#include "view/foreign_toplevel.h"
#include "view/registry.h"
#include "view/view.h"
#include "view/view_capture.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/displaced_workspace.h"
#include "workspace/workspace.h"

#include <optional>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  ForeignToplevel::ForeignToplevel(const ViewServices& services, View& view)
      : m_view(view), m_focus(services.focus), m_overview(services.desktop.overview),
        m_warpPointer(services.pointer.warpTo) {
    if (wlr_foreign_toplevel_manager_v1* manager = services.protocols.foreignToplevels) {
      m_handle = wlr_foreign_toplevel_handle_v1_create(manager);
    }
    if (m_handle != nullptr) {
      m_handle->data = &m_view;
      m_activate.notify = onActivate;
      wl_signal_add(&m_handle->events.request_activate, &m_activate);
      m_close.notify = onClose;
      wl_signal_add(&m_handle->events.request_close, &m_close);
      m_minimize.notify = onMinimize;
      wl_signal_add(&m_handle->events.request_minimize, &m_minimize);
      m_setRectangle.notify = onSetRectangle;
      wl_signal_add(&m_handle->events.set_rectangle, &m_setRectangle);
      m_destroy.notify = onDestroy;
      wl_signal_add(&m_handle->events.destroy, &m_destroy);
      syncIdentity();
      syncState();
    }
    if (wlr_ext_foreign_toplevel_list_v1* list = services.protocols.extForeignToplevels) {
      const wlr_ext_foreign_toplevel_handle_v1_state state = {.title = m_view.title(), .app_id = m_view.appId()};
      m_ext = wlr_ext_foreign_toplevel_handle_v1_create(list, &state);
    }
    if (m_ext != nullptr) {
      m_ext->data = &m_view;
      m_extDestroy.notify = onExtDestroy;
      wl_signal_add(&m_ext->events.destroy, &m_extDestroy);
    }
  }

  ForeignToplevel::~ForeignToplevel() {
    setOutput(nullptr);
    clearRectangle();
    if (m_handle != nullptr) {
      removeListeners();
      wlr_foreign_toplevel_handle_v1_destroy(m_handle);
    }
    if (m_ext != nullptr) {
      wl_list_remove(&m_extDestroy.link);
      wlr_ext_foreign_toplevel_handle_v1_destroy(m_ext);
    }
  }

  void ForeignToplevel::removeListeners() {
    for (wl_listener* listener : {&m_activate, &m_close, &m_minimize, &m_setRectangle, &m_destroy}) {
      wl_list_remove(&listener->link);
    }
  }

  void ForeignToplevel::syncIdentity() {
    const char* title = m_view.title();
    const char* appId = m_view.appId();
    if (m_handle != nullptr) {
      wlr_foreign_toplevel_handle_v1_set_title(m_handle, title != nullptr ? title : "");
      wlr_foreign_toplevel_handle_v1_set_app_id(m_handle, appId != nullptr ? appId : "");
    }
    if (m_ext != nullptr) {
      const wlr_ext_foreign_toplevel_handle_v1_state state = {.title = title, .app_id = appId};
      wlr_ext_foreign_toplevel_handle_v1_update_state(m_ext, &state);
    }
  }

  void ForeignToplevel::syncState() {
    if (m_handle != nullptr) {
      wlr_foreign_toplevel_handle_v1_set_maximized(m_handle, m_view.currentMaximized());
      wlr_foreign_toplevel_handle_v1_set_fullscreen(m_handle, m_view.currentFullscreen());
    }
  }

  void ForeignToplevel::setActivated(bool activated) {
    if (m_handle != nullptr) {
      wlr_foreign_toplevel_handle_v1_set_activated(m_handle, activated);
    }
  }

  void ForeignToplevel::setMinimized(bool minimized) {
    if (m_handle != nullptr) {
      wlr_foreign_toplevel_handle_v1_set_minimized(m_handle, minimized);
    }
  }

  void ForeignToplevel::setOutput(wlr_output* output) {
    if (m_handle == nullptr || output == m_output) {
      return;
    }
    if (m_output != nullptr) {
      wlr_foreign_toplevel_handle_v1_output_leave(m_handle, m_output);
    }
    m_output = output;
    if (m_output != nullptr) {
      wlr_foreign_toplevel_handle_v1_output_enter(m_handle, m_output);
    }
  }

  void ForeignToplevel::clearRectangle() {
    if (m_rectangleSurface != nullptr) {
      wl_list_remove(&m_rectangleSurfaceDestroy.link);
      m_rectangleSurface = nullptr;
    }
  }

  std::optional<wlr_box> ForeignToplevel::minimizeRectangle() const {
    if (m_rectangleSurface == nullptr) {
      return std::nullopt;
    }
    const LayerSurface* layer = LayerSurface::fromSurface(m_rectangleSurface);
    // fromSurface also resolves popups and subsurfaces to their owner, whose origin is not theirs. A window is only
    // drawn on its own output, so a panel elsewhere is no target.
    if (layer == nullptr
        || !layer->mapped()
        || layer->layerSurface()->surface != m_rectangleSurface
        || layer->output() != m_view.currentOutput()) {
      return std::nullopt;
    }
    int x = 0;
    int y = 0;
    wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
    wlr_box box = m_rectangle;
    box.x += x;
    box.y += y;
    return box;
  }

  void ForeignToplevel::handleActivate() {
    if (!m_view.mapped()) {
      return;
    }
    Workspace* workspace = m_view.workspace();
    kLog.debug(
        "foreign-toplevel activate app_id='{}' mapped={} visible={} workspace='{}' other_workspace={}",
        m_view.appId() != nullptr ? m_view.appId() : "", m_view.mapped(), m_view.onActiveWorkspace(),
        workspace != nullptr ? workspace->name() : "", workspace != nullptr && !workspace->active()
    );
    m_focus.focusView(&m_view, FocusReason::ForeignActivation);
    if (config().input.cursor.followsFocus && (!m_overview.active())) {
      m_warpPointer(m_view);
    }
  }

  void ForeignToplevel::onActivate(wl_listener* listener, void* /*data*/) {
    ForeignToplevel* self = wl_container_of(listener, self, m_activate); // NOLINT(modernize-use-auto)
    self->handleActivate();
  }

  void ForeignToplevel::onClose(wl_listener* listener, void* /*data*/) {
    ForeignToplevel* self = wl_container_of(listener, self, m_close); // NOLINT(modernize-use-auto)
    self->m_view.requestClose();
  }

  void ForeignToplevel::onMinimize(wl_listener* listener, void* data) {
    ForeignToplevel* self = wl_container_of(listener, self, m_minimize); // NOLINT(modernize-use-auto)
    if (!self->m_view.mapped()) {
      return;
    }
    // Unminimizing shows the window where it was without focusing it; a foreign-toplevel client activates separately.
    if (static_cast<wlr_foreign_toplevel_handle_v1_minimized_event*>(data)->minimized) {
      self->m_view.requestMinimize();
    } else {
      self->m_view.setMinimized(false);
    }
  }

  void ForeignToplevel::onSetRectangle(wl_listener* listener, void* data) {
    ForeignToplevel* self = wl_container_of(listener, self, m_setRectangle); // NOLINT(modernize-use-auto)
    const auto& event = *static_cast<wlr_foreign_toplevel_handle_v1_set_rectangle_event*>(data);
    self->clearRectangle();
    // An empty rectangle withdraws the hint.
    if (event.width <= 0 || event.height <= 0) {
      return;
    }
    self->m_rectangleSurface = event.surface;
    self->m_rectangle = {.x = event.x, .y = event.y, .width = event.width, .height = event.height};
    self->m_rectangleSurfaceDestroy.notify = onRectangleSurfaceDestroy;
    wl_signal_add(&event.surface->events.destroy, &self->m_rectangleSurfaceDestroy);
  }

  void ForeignToplevel::onDestroy(wl_listener* listener, void* /*data*/) {
    ForeignToplevel* self = wl_container_of(listener, self, m_destroy); // NOLINT(modernize-use-auto)
    self->removeListeners();
    self->m_handle = nullptr;
    self->m_output = nullptr;
  }

  void ForeignToplevel::onExtDestroy(wl_listener* listener, void* /*data*/) {
    ForeignToplevel* self = wl_container_of(listener, self, m_extDestroy); // NOLINT(modernize-use-auto)
    wl_list_remove(&self->m_extDestroy.link);
    self->m_ext = nullptr;
  }

  void ForeignToplevel::onRectangleSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    ForeignToplevel* self = wl_container_of(listener, self, m_rectangleSurfaceDestroy); // NOLINT(modernize-use-auto)
    self->clearRectangle();
  }

  const char* View::extForeignIdentifier() const {
    const auto* handle = extForeignHandle();
    return handle != nullptr ? handle->identifier : nullptr;
  }

  wlr_ext_foreign_toplevel_handle_v1* View::extForeignHandle() const {
    return m_foreign != nullptr ? m_foreign->extHandle() : nullptr;
  }

  void View::setForeignActivated(bool activated) {
    if (m_activated == activated) {
      return;
    }
    m_activated = activated;
    if (m_foreign != nullptr) {
      m_foreign->setActivated(activated);
    }
    m_services.session.events.changed(StateEvent::Windows);
  }

  void View::enterForeignOutput() {
    DesktopOutput* output = nullptr;
    if (m_workspace != nullptr && m_workspace->group() != nullptr && m_workspace->group()->output() != nullptr) {
      output = m_workspace->group()->output();
    } else {
      output = m_services.scene.outputs.preferred();
    }
    enterForeignOutput(output);
  }

  void View::enterForeignOutput(DesktopOutput* output) {
    if (m_foreign != nullptr) {
      m_foreign->setOutput(output != nullptr ? output->wlr() : nullptr);
    }
  }

  void View::leaveForeignOutput() { enterForeignOutput(nullptr); }

  void View::updateForeignState() {
    if (m_foreign != nullptr) {
      m_foreign->syncState();
    }
  }

  void View::updateForeignIdentity() {
    m_services.desktop.overview.refreshAppIcons(this);
    if (m_foreign != nullptr) {
      m_foreign->syncIdentity();
    }
    m_services.session.events.changed(StateEvent::Windows);
  }

  void View::handleSetTitle() {
    syncSsdFrame();
    updateForeignIdentity();
    if (m_workspace != nullptr) {
      m_workspace->tabs().memberChanged(this);
    }
    // A title the client set settles the opening rules even when it is empty: an empty title is matchable, an absent
    // one is not. applyWindowRules refreshes dynamic effects itself.
    if (!m_opening.titleSettled && title() != nullptr) {
      m_opening.titleSettled = true;
      m_opening.appId = ruleText(appId());
      m_opening.title = ruleText(title());
      applyWindowRules();
    } else {
      applyDynamicRules();
    }
    // A rule may opt this dialog, or the dialogs of this window, out of attaching by title.
    if (m_mapped) {
      reconcileAttachment();
      reconcileDialogAttachments();
    }
  }

  void View::handleSetAppId() {
    kLog.debug("app_id='{}'", appId() != nullptr ? appId() : "");
    updateForeignIdentity();
    // A tab without a title is labelled with its app id.
    if (m_workspace != nullptr) {
      m_workspace->tabs().memberChanged(this);
    }
    if (!m_opening.titleSettled) {
      // Title hasn't arrived yet. If no rule cares about title, we can settle now.
      // Otherwise only update non-disruptive effects; disruptive rules wait for the title.
      if (!anyWindowRuleHasTitlePattern(config())) {
        m_opening.titleSettled = true;
        m_opening.appId = ruleText(appId());
        m_opening.title = ruleText(title());
        applyWindowRules();
      } else {
        applyDynamicRules();
      }
    } else {
      applyDynamicRules();
    }
    if (m_mapped) {
      reconcileAttachment();
      reconcileDialogAttachments();
      if (DesktopOutput* output = currentOutput()) {
        output->colorChanged();
      }
    }
  }

  void View::refreshCaptureProtection() {
    const auto parent = [](View& view) -> View* {
      wlr_surface* surface = nullptr;
      if (view.m_toplevel != nullptr && view.m_toplevel->parent != nullptr) {
        surface = view.m_toplevel->parent->base->surface;
      } else if (view.m_xsurface != nullptr && view.m_xsurface->parent != nullptr) {
        surface = view.m_xsurface->parent->surface;
      }
      return surface != nullptr ? View::fromSurface(surface) : nullptr;
    };
    const auto effective = [this, &parent](View& view) {
      bool excluded = false;
      size_t remaining = m_services.desktop.views.all().size();
      View* owner = &view;
      for (; owner != nullptr && remaining > 0; owner = parent(*owner), --remaining) {
        excluded |= owner->m_ruleCaptureBlocked;
        if (owner->m_workspace != nullptr) {
          excluded |= owner->m_workspace->captureBlocked();
        }
        // At the workspace limit, evacuated windows share a native workspace and retain their own origin.
        if (const auto& home = owner->m_displacedHome; home && !home->layoutProtectionOnly && home->workspaceOrigin) {
          excluded |= home->workspaceOrigin->captureBlocked(config());
        }
      }
      return excluded || owner != nullptr;
    };
    if (m_captureBlocked == effective(*this)) {
      return;
    }
    // Resolve complete parent chains independently of reload/registry order.
    for (const auto& entry : m_services.desktop.views.all()) {
      if (entry == nullptr) {
        continue;
      }
      View& view = *entry;
      const bool excluded = effective(view);
      if (excluded == view.m_captureBlocked) {
        continue;
      }
      view.m_captureBlocked = excluded;
      // Allocation failure makes scene captures fail closed, without hiding the local view.
      (void)umbrielfx_scene_node_set_capture_excluded(&view.m_sceneTree->node, excluded);
      if (excluded) {
        // Copy submission stops immediately; destruction is deferred past the
        // new-session/rule-evaluation stack that may have enabled protection.
        view.m_capture->revoke();
      }
    }
    m_services.hooks.captureProtectionChanged();
    for (const auto& output : m_services.scene.outputs.all()) {
      output->scheduleFullFrame();
    }
    m_services.frames.scheduleSuspensionSync();
  }

} // namespace umbriel
