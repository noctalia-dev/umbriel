#include "output/scanout_observer.h"

#include "core/log.h"
#include "core/state_events.h"
#include "scene/desktop_output.h"
#include "view/view.h"
#include "wlr.h"

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    std::string_view reasonName(wlr_scene_direct_scanout_status status) {
      switch (status) {
      case WLR_SCENE_DIRECT_SCANOUT_ACTIVE:
        return "";
      case WLR_SCENE_DIRECT_SCANOUT_DISABLED:
        return "disabled";
      case WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE:
        return "no_candidate";
      case WLR_SCENE_DIRECT_SCANOUT_COMPOSITED:
        return "composited";
      case WLR_SCENE_DIRECT_SCANOUT_EFFECTS:
        return "effects";
      case WLR_SCENE_DIRECT_SCANOUT_COLOR:
        return "color_conversion";
      case WLR_SCENE_DIRECT_SCANOUT_CAPTURE:
        return "capture";
      case WLR_SCENE_DIRECT_SCANOUT_CROPPED:
        return "cropped";
      case WLR_SCENE_DIRECT_SCANOUT_TRANSFORM:
        return "transform";
      case WLR_SCENE_DIRECT_SCANOUT_MODESET:
        return "modeset";
      case WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED:
        return "render_locked";
      case WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR:
        return "software_cursor";
      case WLR_SCENE_DIRECT_SCANOUT_REJECTED:
        return "rejected";
      case WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE:
        return "debug_damage";
      }
      return "unknown";
    }
  } // namespace

  ScanoutObserver::SceneCommit::SceneCommit(ScanoutObserver& observer, const wlr_output_state& state)
      : m_observer(observer) {
    wl_list_init(&m_commit.link);
    if ((state.committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state.buffer == nullptr) {
      return;
    }
    // The submitted state owns the buffer for this scope. Snapshot the decision before commit callbacks can change
    // the scene, and avoid attributing a later cursor or metadata commit to an earlier failed scene build.
    m_buffer = state.buffer;
    m_state = observer.built(m_surface);
    m_commit.notify = onCommit;
    wl_signal_add(&observer.m_output.wlr()->events.commit, &m_commit);
  }

  ScanoutObserver::SceneCommit::~SceneCommit() { wl_list_remove(&m_commit.link); }

  void ScanoutObserver::SceneCommit::onCommit(wl_listener* listener, void* data) {
    SceneCommit* self;
    self = wl_container_of(listener, self, m_commit);
    const auto* event = static_cast<wlr_output_event_commit*>(data);
    if ((event->state->committed & WLR_OUTPUT_STATE_BUFFER) == 0 || event->state->buffer != self->m_buffer) {
      return;
    }
    self->m_observer.m_surface.set(event->output->enabled ? self->m_surface.surface() : nullptr);
    self->m_observer.record(self->m_state, event->output->commit_seq);
    // A synchronous backend attempt can account for this built buffer only once.
    wl_list_remove(&self->m_commit.link);
    wl_list_init(&self->m_commit.link);
  }

  ScanoutObserver::ScanoutObserver(const DesktopOutput& output, const StateEvents& events)
      : m_output(output), m_events(events), m_surface(output.wlr()),
        m_settleTimer(wl_event_loop_add_timer(output.wlr()->event_loop, onSettled, this)) {}

  ScanoutObserver::~ScanoutObserver() {
    if (m_settleTimer != nullptr) {
      wl_event_source_remove(m_settleTimer);
    }
  }

  DirectScanoutState ScanoutObserver::built(ScanoutSurface& candidate) const {
    const wlr_scene_direct_scanout_status status = wlr_scene_output_direct_scanout_status(m_output.sceneOutput());
    DirectScanoutState state;
    state.active = status == WLR_SCENE_DIRECT_SCANOUT_ACTIVE;
    state.reason = reasonName(status);
    if (wlr_scene_buffer* buffer = wlr_scene_output_direct_scanout_buffer(m_output.sceneOutput())) {
      wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
      if (sceneSurface != nullptr) {
        candidate.set(sceneSurface->surface);
      }
      const View* view =
          sceneSurface != nullptr ? View::fromSurface(wlr_surface_get_root_surface(sceneSurface->surface)) : nullptr;
      if (view != nullptr) {
        state.windowId = view->foreign().identifier() != nullptr ? view->foreign().identifier() : "";
        state.appId = view->role().appId() != nullptr ? view->role().appId() : "";
        state.title = view->role().title() != nullptr ? view->role().title() : "";
      }
    }
    return state;
  }

  void ScanoutObserver::record(const DirectScanoutState& state, uint32_t commitSeq) {
    // Restarting the wait on every change settles only a state that held for the whole interval.
    const DirectScanoutTracker::Observation observation = m_tracker.recordCommit(state, commitSeq);
    if (observation != DirectScanoutTracker::Observation::Unchanged && m_settleTimer != nullptr) {
      const bool pending = observation == DirectScanoutTracker::Observation::Pending;
      wl_event_source_timer_update(m_settleTimer, pending ? DirectScanoutTracker::kSettleMs : 0);
    }
  }

  int ScanoutObserver::onSettled(void* data) {
    auto* self = static_cast<ScanoutObserver*>(data);
    if (!self->m_tracker.settle()) {
      return 0;
    }
    const DirectScanoutState& state = self->m_tracker.settled();
    if (self->m_tracker.settledChangeIsNotable()) {
      const char* name = self->m_output.wlr()->name;
      if (state.active) {
        kLog.info(
            "output '{}': direct scanout on ({} \"{}\")", name, state.appId.empty() ? "unknown" : state.appId,
            state.title
        );
      } else {
        kLog.info("output '{}': direct scanout off ({})", name, state.reason);
      }
    }
    self->m_events.changed(StateEvent::Outputs);
    return 0;
  }

} // namespace umbriel
