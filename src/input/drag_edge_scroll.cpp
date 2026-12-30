#include "input/drag_edge_scroll.h"

#include "config/config.h"
#include "core/event_time.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "input/pointer_grab.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <cmath>

namespace umbriel {

  namespace {
    constexpr int kTickMs = 16;
    constexpr uint32_t kMaxElapsedMs = 50;
  } // namespace

  DragEdgeScroll::DragEdgeScroll(
      const wlr_cursor& pointer, SessionContext session, InputTargets targets, const PointerGrab& grab
  )
      : m_pointer(pointer), m_session(session), m_targets(targets), m_grab(grab) {}

  DragEdgeScroll::~DragEdgeScroll() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  DragEdgeScroll::Targets DragEdgeScroll::findTargets() const {
    DragEdgeScroll::Targets targets;
    const InputConfig::DragEdgeScroll& edge = config().input.dragEdgeScroll;
    Overview& overview = m_targets.desktop.overview;
    // An overview card drag is a first-class drag here: it may slide the strip AND the workspace filmstrip. Data
    // drags AND compositor tiled moves keep the overview exclusion (DnD-overview semantics, pinned by
    // drag/data_drag_edge_scroll.sh; the MoveGrab-in-overview drag model belongs to a later wave). A concurrent
    // pointer-scroll button press owns the motion while it runs, so the card's frozen drop row must not pair
    // with the live pointer's edge ramp; the machinery stands down until the hold is the card's alone. A card
    // drag measures from the output's edges, the other drags from the usable area's.
    const bool cardDrag = overview.cardDrag().edgeScrolls();
    const bool tiledMove = m_grab.isDraggingIntoLayout();
    if (!edge.enabled
        || m_session.state.hidden()
        || (m_session.seat.seat()->drag == nullptr && !tiledMove && !cardDrag)
        || (overview.active() && !cardDrag)) {
      return targets;
    }

    wlr_output* wlrOutput = wlr_output_layout_output_at(m_targets.outputs.layout(), m_pointer.x, m_pointer.y);
    DesktopOutput* output = DesktopOutput::from(wlrOutput);
    WorkspaceGroup* group = output != nullptr ? m_targets.desktop.workspaces.groupOn(output) : nullptr;
    Workspace* active = group != nullptr ? group->active() : nullptr;
    if (output == nullptr || active == nullptr) {
      return targets;
    }

    Workspace* workspace = cardDrag ? overview.cardDrag().scrollWorkspace(*output) : active;

    wlr_box area{};
    if (cardDrag) {
      wlr_output_layout_get_box(m_targets.outputs.layout(), wlrOutput, &area);
    } else {
      area = active->usableArea();
    }
    const auto edgeSpeed = [&](bool verticalAxis, double* speed) {
      *speed = 0;
      if (cardDrag && overview.cardDrag().axisOwner(verticalAxis) != DragScrollOwner::Idle) {
        return false;
      }
      const double origin = verticalAxis ? area.y : area.x;
      const double extent = verticalAxis ? area.height : area.width;
      if (extent <= 0) {
        return false;
      }
      const double trigger = std::min(static_cast<double>(edge.triggerZone), extent / 2.0);
      const double position = verticalAxis ? m_pointer.y : m_pointer.x;
      if (cardDrag) {
        *speed = DragNavigation::edgeVelocity(position, origin, extent, trigger, edge.maxSpeed);
      } else if (position < origin + trigger) {
        *speed = -edge.maxSpeed * std::clamp((origin + trigger - position) / trigger, 0.0, 1.0);
      } else if (position > origin + extent - trigger) {
        *speed = edge.maxSpeed * std::clamp((position - (origin + extent - trigger)) / trigger, 0.0, 1.0);
      }
      return *speed != 0;
    };

    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling != nullptr && !scrolling->columns().empty()) {
      const bool vertical = workspace->scrollingVertical();
      double speed = 0;
      if (edgeSpeed(vertical, &speed)) {
        const double oldScroll = scrolling->scroll();
        const auto maximum = static_cast<double>(scrolling->maxScroll(workspace->scrollViewportExtent()));
        const bool atScrollLimit = (speed < 0 && oldScroll <= 0) || (speed > 0 && oldScroll >= maximum);
        if (maximum > 0 && !atScrollLimit) {
          targets.workspace = workspace;
          targets.workspaceSpeed = speed;
        }
      }
    }

    if (cardDrag) {
      targets.card = &overview.cardDrag();
      const bool verticalAxis = group->workspaceAxis() == WorkspaceAxis::Vertical;
      double speed = 0;
      if (edgeSpeed(verticalAxis, &speed) && overview.cardDrag().canEdgeScrollRows(*output, speed)) {
        targets.filmstrip = output;
        targets.filmstripSpeed = speed;
      }
    }
    return targets;
  }

  void DragEdgeScroll::update() {
    const InputConfig::DragEdgeScroll& edge = config().input.dragEdgeScroll;
    const Targets targets = findTargets();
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
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_session.seat.seat()->display), onTimer, this);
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
          if (m_active.card != nullptr) {
            m_active.card->scrollStrip(*m_active.workspace, nextScroll, true);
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
        m_active.card->edgeScrollRows(*m_active.filmstrip, m_active.filmstripSpeed, elapsed);
      }
    }
    if (m_armed) {
      wl_event_source_timer_update(m_timer, kTickMs);
    }
    return 0;
  }

} // namespace umbriel
