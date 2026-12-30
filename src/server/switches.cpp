#include "server/switches.h"

#include "config/config.h"
#include "core/log.h"
#include "server/server.h"
#include "wlr.h"

#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  Switches::~Switches() {
    if (m_reconcileIdle != nullptr) {
      wl_event_source_remove(m_reconcileIdle);
    }
    for (const auto& entry : m_devices) {
      wl_list_remove(&entry->destroy.link);
      wl_list_remove(&entry->toggle.link);
    }
  }

  void Switches::add(wlr_input_device* device) {
    auto entry = std::make_unique<Device>();
    entry->owner = this;
    entry->device = device;
    if (wlr_input_device_is_libinput(device) != 0) {
      if (libinput_device* handle = wlr_libinput_get_device_handle(device);
          handle != nullptr && libinput_device_switch_has_switch(handle, LIBINPUT_SWITCH_LID) == 1) {
        // libinput defines OFF as the initial logical state and emits no event
        // to confirm it. Its queued initial ON event, when present, is handled
        // before the event loop reaches the reconciliation idle callback.
        entry->lidSource = m_lidState.addSource(LidState::Open);
      }
    }
    entry->destroy.notify = onDestroy;
    wl_signal_add(&device->events.destroy, &entry->destroy);
    entry->toggle.notify = onToggle;
    wl_signal_add(&wlr_switch_from_input_device(device)->events.toggle, &entry->toggle);
    const bool tracksLid = entry->lidSource.has_value();
    m_devices.push_back(std::move(entry));
    if (tracksLid) {
      scheduleReconcile();
    }
    kLog.info("input: added switch device '{}'", device->name != nullptr ? device->name : "unknown");
  }

  void Switches::start() {
    m_lidState.setReady();
    reconcile();
  }

  void Switches::onDestroy(wl_listener* listener, void* /*data*/) {
    Device* watch;
    watch = wl_container_of(listener, watch, destroy);
    Switches* self = watch->owner;
    wl_list_remove(&watch->destroy.link);
    wl_list_remove(&watch->toggle.link);
    if (watch->lidSource) {
      self->m_lidState.removeSource(*watch->lidSource);
      self->scheduleReconcile();
    }
    std::erase_if(self->m_devices, [watch](const std::unique_ptr<Device>& entry) { return entry.get() == watch; });
  }

  void Switches::onToggle(wl_listener* listener, void* data) {
    Device* watch;
    watch = wl_container_of(listener, watch, toggle);
    const auto* event = static_cast<wlr_switch_toggle_event*>(data);
    if (event->switch_type != WLR_SWITCH_TYPE_LID) {
      return;
    }
    Switches* self = watch->owner;
    const LidState state = event->switch_state == WLR_SWITCH_STATE_ON ? LidState::Closed : LidState::Open;
    if (watch->lidSource) {
      self->m_lidState.updateSource(*watch->lidSource, state);
    } else {
      // Non-libinput switch devices have no capability query. Their first LID
      // event proves that they are a logical lid source.
      watch->lidSource = self->m_lidState.addSource(state);
    }
    self->scheduleReconcile();
  }

  void Switches::scheduleReconcile() {
    if (m_server.sessionState().stopping() || m_reconcileIdle != nullptr) {
      return;
    }
    m_reconcileIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_server.display()), onReconcileIdle, this);
    if (m_reconcileIdle == nullptr) {
      kLog.error("failed to register lid-state reconciliation idle source");
    }
  }

  void Switches::onReconcileIdle(void* data) {
    auto* self = static_cast<Switches*>(data);
    self->m_reconcileIdle = nullptr;
    self->reconcile();
  }

  void Switches::reconcile() {
    const std::optional<LidState> transition = m_lidState.takeTransition();
    if (!transition) {
      return;
    }
    if (*transition == LidState::Closed) {
      kLog.info("lid closed");
      if (!config().events.lidClose.empty()) {
        m_server.launcher().spawn({.command = config().events.lidClose.c_str(), .description = "events.lid_close"});
      }
    } else {
      kLog.info("lid opened");
      if (!config().events.lidOpen.empty()) {
        m_server.launcher().spawn({.command = config().events.lidOpen.c_str(), .description = "events.lid_open"});
      }
    }
  }

} // namespace umbriel
