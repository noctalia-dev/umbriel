#include "server/capture_sessions.h"

#include "core/log.h"
#include "input/seat.h"
#include "output/output.h"
#include "scene/output_effects.h"
#include "server/output_region_capture_protocol.h"
#include "server/server.h"
#include "view/view.h"
#include "view/view_capture.h"
#include "wlr.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  void CaptureSessions::start() {
    auto* toplevelManager = wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(m_server.display(), 1);
    wlr_ext_image_copy_capture_manager_v1* copyManager =
        wlr_ext_image_copy_capture_manager_v1_create(m_server.display(), 1);
    if (toplevelManager == nullptr || copyManager == nullptr) {
      throw std::runtime_error("failed to create image-copy-capture manager");
    }
    m_toplevelRequest.notify = onToplevelRequest;
    wl_signal_add(&toplevelManager->events.new_request, &m_toplevelRequest);
    m_newSession.notify = onNewSession;
    wl_signal_add(&copyManager->events.new_session, &m_newSession);
  }

  void CaptureSessions::disconnect() {
    wl_list_remove(&m_newSession.link);
    wl_list_remove(&m_toplevelRequest.link);
    // A session that outlives this point still holds the watch's listener, so unlink it before freeing the watch.
    for (const auto& watch : m_sessions) {
      wl_list_remove(&watch->destroy.link);
    }
    m_sessions.clear();
  }

  bool CaptureSessions::captures(const wlr_output* output) const {
    return output != nullptr && std::ranges::any_of(m_sessions, [output](const std::unique_ptr<Watch>& watch) {
             return watch->session != nullptr && watch->output == output;
           });
  }

  bool CaptureSessions::captures(const View& view) const {
    return std::ranges::any_of(m_sessions, [&view](const std::unique_ptr<Watch>& watch) {
      return watch->session != nullptr && view.capture().has(watch->session->source);
    });
  }

  namespace {
    // wlroots never announces ext-image-copy-capture cursor sessions and their struct is private, so the only
    // public trace of "this client asked for cursor metadata for this source" is the update listener the session
    // attaches to that source's cursor. Probing it per source keeps a cursor session bound to output A from
    // pacing the same client's pixel-only capture of output B. The seat is only what the interface takes; the
    // output source ignores it.
    constexpr std::string_view kSourceInterface = "ext_image_capture_source_v1";

    struct CursorSessionProbe {
      const wlr_output* output = nullptr;
      wlr_seat* seat = nullptr;
      bool found = false;
    };

    wl_iterator_result probeCursorSession(wl_resource* resource, void* data) {
      auto* probe = static_cast<CursorSessionProbe*>(data);
      const char* klass = wl_resource_get_class(resource);
      if (klass == nullptr || std::string_view(klass) != kSourceInterface) {
        return WL_ITERATOR_CONTINUE;
      }
      wlr_ext_image_capture_source_v1* source = wlr_ext_image_capture_source_v1_from_resource(resource);
      if (source == nullptr || wlr_output_try_from_ext_image_capture_source_v1(source) != probe->output) {
        return WL_ITERATOR_CONTINUE;
      }
      // Only a live cursor session for exactly this source has a listener here; its destroy path removes it.
      const wlr_ext_image_capture_source_v1_cursor* cursor = source->impl->get_pointer_cursor(source, probe->seat);
      if (cursor != nullptr && !wl_list_empty(&cursor->events.update.listener_list)) {
        probe->found = true;
        return WL_ITERATOR_STOP;
      }
      return WL_ITERATOR_CONTINUE;
    }
  } // namespace

  bool CaptureSessions::readsCursor(const wlr_output* output) const {
    if (output == nullptr) {
      return false;
    }
    for (const auto& watch : m_sessions) {
      if (watch->session == nullptr || watch->output != output) {
        continue;
      }
      wl_client* client = wl_resource_get_client(watch->session->resource);
      if (client == nullptr) {
        continue;
      }
      CursorSessionProbe probe{.output = output, .seat = m_server.seat() != nullptr ? m_server.seat()->wlr() : nullptr};
      wl_client_for_each_resource(client, probeCursorSession, &probe);
      if (probe.found) {
        return true;
      }
    }
    return false;
  }

  void CaptureSessions::onNewSession(wl_listener* listener, void* data) {
    CaptureSessions* self;
    self = wl_container_of(listener, self, m_newSession);
    auto* session = static_cast<wlr_ext_image_copy_capture_session_v1*>(data);
    auto watch = std::make_unique<Watch>();
    watch->owner = self;
    watch->session = session;
    watch->output = wlr_output_try_from_ext_image_capture_source_v1(session->source);
    if (watch->output == nullptr) {
      // A region source shares its output's frames, so it counts as capturing that output.
      watch->output = OutputRegionCaptureProtocol::outputFromSource(session->source);
    }
    watch->destroy.notify = onSessionDestroy;
    wl_signal_add(&session->events.destroy, &watch->destroy);
    self->m_sessions.push_back(std::move(watch));
    self->m_server.clientFrames().scheduleSuspensionSync();
    self->refreshRules(session->source);
    self->refreshScreenCast(self->m_sessions.back()->output);
  }

  // The session's render lock is released after this signal; the frame it schedules runs from an idle, without it.
  void CaptureSessions::onSessionDestroy(wl_listener* listener, void* /*data*/) {
    Watch* watch;
    watch = wl_container_of(listener, watch, destroy);
    CaptureSessions* self = watch->owner;
    wlr_ext_image_capture_source_v1* source = watch->session->source;
    wlr_output* captured = watch->output;
    wl_list_remove(&watch->destroy.link);
    std::erase_if(self->m_sessions, [watch](const std::unique_ptr<Watch>& entry) { return entry.get() == watch; });
    for (const auto& output : self->m_server.outputs().all()) {
      output->scheduleEffectCaptureRelease();
    }
    self->m_server.clientFrames().scheduleSuspensionSync();
    self->refreshRules(source);
    self->refreshScreenCast(captured);
  }

  // `effects.screen_cast` follows the sessions on an output source; only that output rebinds.
  void CaptureSessions::refreshScreenCast(wlr_output* output) {
    DesktopOutput* target = DesktopOutput::from(output);
    if (target == nullptr) {
      return;
    }
    const std::string before(target->effects().screenSlot().effectiveName());
    m_server.effectSelections().resolveOutput(*target);
    if (target->effects().screenSlot().effectiveName() != before) {
      kLog.debug("{} screen effect '{}' -> '{}'", output->name, before, target->effects().screenSlot().effectiveName());
      target->effects().apply();
    }
  }

  // `match.is_cast_target` follows the sessions on a window's source. Output sources match no view and change nothing.
  // Closing a cast window ends its session from inside ~View, while the registry holds the dying entry as null.
  void CaptureSessions::refreshRules(const wlr_ext_image_capture_source_v1* source) {
    for (const auto& view : m_server.registry().all()) {
      if (view != nullptr && view->capture().has(source)) {
        view->refreshStateRuleEffects();
      }
    }
  }

  void CaptureSessions::onToplevelRequest(wl_listener* listener, void* data) {
    CaptureSessions* self;
    self = wl_container_of(listener, self, m_toplevelRequest);
    auto* request = static_cast<wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request*>(data);

    if (request->toplevel_handle == nullptr || request->toplevel_handle->data == nullptr) {
      wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr);
      return;
    }
    auto* view = static_cast<View*>(request->toplevel_handle->data);

    wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(
        request,
        view->captureBlocked() ? nullptr
                               : view->capture().requestSource(
                                     request->client, wl_display_get_event_loop(self->m_server.display()),
                                     self->m_server.allocator(), self->m_server.renderer()
                                 )
    );
  }

} // namespace umbriel
