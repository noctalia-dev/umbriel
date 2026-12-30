#include "input/drag_edge_scroll.h"

#include "config/config.h"
#include "input/event_time.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {

  namespace {
    constexpr int kTickMs = 16;
    constexpr uint32_t kMaxElapsedMs = 50;
  } // namespace

  DragEdgeScroll::DragEdgeScroll(wl_event_loop* loop, std::function<Targets()> targets)
      : m_loop(loop), m_targets(std::move(targets)) {}

  DragEdgeScroll::~DragEdgeScroll() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void DragEdgeScroll::update() {
    const Config::Input::DragEdgeScroll& edge = config().input.dragEdgeScroll;
    const Targets targets = m_targets();
    if (targets.workspace == nullptr && targets.filmstrip == nullptr) {
      cancel();
      return;
    }
    const uint32_t now = monotonicMsec();
    if (targets.workspace != m_active.workspace
        || std::signbit(targets.workspaceSpeed) != std::signbit(m_active.workspaceSpeed)) {
      settleStrip();
      m_stripClock = {.since = now};
    }
    if (targets.filmstrip != m_active.filmstrip
        || std::signbit(targets.filmstripSpeed) != std::signbit(m_active.filmstripSpeed)) {
      m_rowClock = {.since = now};
    }
    m_active = targets;
    if (m_armed) {
      return;
    }
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(m_loop, onTimer, this);
      if (m_timer == nullptr) {
        return;
      }
    }
    m_armed = true;
    wl_event_source_timer_update(m_timer, edge.delayMs > 0 ? edge.delayMs : kTickMs);
  }

  void DragEdgeScroll::cancel() {
    if (m_timer != nullptr) {
      wl_event_source_timer_update(m_timer, 0);
    }
    settleStrip();
    m_active = {};
    m_armed = false;
  }

  void DragEdgeScroll::settleStrip() {
    if (Workspace* workspace = m_active.workspace) {
      m_active.workspace = nullptr;
      if (ScrollingLayout* scrolling = workspace->scrollingLayout();
          scrolling != nullptr && scrolling->settleScroll()) {
        workspace->markArrange(false);
      }
    }
  }

  void DragEdgeScroll::forget(const Workspace* workspace) {
    if (m_active.workspace == workspace) {
      m_active.workspace = nullptr;
    }
  }

  int DragEdgeScroll::onTimer(void* data) { return static_cast<DragEdgeScroll*>(data)->tick(); }

  uint32_t DragEdgeScroll::Clock::advance(uint32_t now, uint32_t delay) {
    const uint32_t age = now - since;
    if (!moving && age < delay) {
      return 0;
    }
    const uint32_t elapsed = moving ? age : age - delay;
    moving = true;
    since = now;
    return std::min(elapsed, kMaxElapsedMs);
  }

  int DragEdgeScroll::tick() {
    update();
    if (!m_armed) {
      return 0;
    }
    const uint32_t now = monotonicMsec();
    const auto delay = static_cast<uint32_t>(config().input.dragEdgeScroll.delayMs);
    if (m_active.workspace != nullptr) {
      const uint32_t elapsed = m_stripClock.advance(now, delay);
      if (elapsed > 0) {
        ScrollingLayout* scrolling = m_active.workspace->scrollingLayout();
        const auto maximum = scrolling != nullptr
            ? static_cast<double>(scrolling->maxScroll(m_active.workspace->scrollViewportExtent()))
            : 0.0;
        const double oldScroll = scrolling != nullptr ? scrolling->scroll() : 0.0;
        const double nextScroll = scrolling != nullptr
            ? std::clamp(oldScroll + m_active.workspaceSpeed * static_cast<double>(elapsed) / 1000.0, 0.0, maximum)
            : oldScroll;
        if (nextScroll == oldScroll) {
          // Nothing left to move: sink the strip and let the filmstrip (if any) carry the machine, else stop.
          settleStrip();
          m_active.workspaceSpeed = 0;
        } else {
          if (m_active.overview != nullptr) {
            m_active.overview->panDragStrip(*m_active.workspace, nextScroll, true);
          } else {
            scrolling->setInteractiveScroll(nextScroll);
            m_active.workspace->markArrange(false);
          }
        }
      }
    }
    if (m_active.filmstrip != nullptr) {
      const uint32_t elapsed = m_rowClock.advance(now, delay);
      if (elapsed > 0) {
        m_active.overview->advanceFilmstripEdgeScroll(*m_active.filmstrip, m_active.filmstripSpeed, elapsed);
      }
    }
    if (m_armed) {
      wl_event_source_timer_update(m_timer, kTickMs);
    }
    return 0;
  }

} // namespace umbriel
