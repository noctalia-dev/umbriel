#include "input/hot_zones.h"

#include "config/config.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "input/bindings.h"
#include "input/hover_focus.h"
#include "layer/layer_surfaces.h"
#include "output/direction.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace umbriel {

  namespace {
    constexpr double kHotCornerExtent = 8.0;
  } // namespace

  HotZones::HotZones(
      const wlr_cursor& pointer, SessionContext session, InputTargets targets, HoverFocus& hover, Bindings& bindings
  )
      : m_pointer(pointer), m_session(session), m_targets(targets), m_hover(hover), m_bindings(bindings) {}

  HotZones::~HotZones() {
    if (m_cornerTimer != nullptr) {
      wl_event_source_remove(m_cornerTimer);
    }
  }

  void HotZones::applyConfig() {
    cancelCorner();
    updateCorner();
    m_edges.reset();
  }

  bool HotZones::overviewOpen() const { return m_targets.desktop.overview.interactive(); }

  bool HotZones::blocked() const {
    // The open overview owns the pointer regardless of exclusive-keyboard layers (a shell may keep a keyboard capture
    // over it), so those layers do not block hot zones there. A closing overview follows the desktop rule.
    const wlr_seat* seat = m_session.seat.seat();
    return !m_targets.hold.none()
        || m_session.state.hidden()
        || (!overviewOpen() && m_targets.desktop.layers.exclusiveKeyboard() != nullptr)
        || seat->drag != nullptr
        || seat->pointer_state.button_count != 0;
  }

  const Keybind* HotZones::cornerAction(size_t* cornerIndex) const {
    const HotCornersConfig& configured = config().hotCorners;
    if (blocked()) {
      return nullptr;
    }

    wlr_output* output = wlr_output_layout_output_at(m_targets.outputs.layout(), m_pointer.x, m_pointer.y);
    wlr_box box{};
    if (output == nullptr) {
      return nullptr;
    }
    wlr_output_layout_get_box(m_targets.outputs.layout(), output, &box);

    // A small logical area lets delayed corners remain reachable beside another output.
    const double horizontalExtent = std::min(kHotCornerExtent, box.width / 2.0);
    const double verticalExtent = std::min(kHotCornerExtent, box.height / 2.0);
    const bool left = m_pointer.x < box.x + horizontalExtent;
    const bool right = m_pointer.x >= box.x + box.width - horizontalExtent;
    const bool top = m_pointer.y < box.y + verticalExtent;
    const bool bottom = m_pointer.y >= box.y + box.height - verticalExtent;
    size_t index = configured.corners.size();
    if (left && top) {
      index = 0;
    } else if (right && top) {
      index = 1;
    } else if (left && bottom) {
      index = 2;
    } else if (right && bottom) {
      index = 3;
    }
    if (index == configured.corners.size()) {
      return nullptr;
    }
    const HotCornerConfig& corner = configured.corners[index];
    if (!corner.enabled || !corner.action || fullscreenBlocks(DesktopOutput::from(output))) {
      return nullptr;
    }
    *cornerIndex = index;
    return &*corner.action;
  }

  bool HotZones::fullscreenBlocks(const DesktopOutput* output) const {
    View* focused = View::fromSurface(m_session.seat.surface());
    // Zone handling precedes pointer-output refocus. Use the destination's remembered focus when the seat is
    // elsewhere, including click-to-focus sessions where crossing outputs does not move keyboard focus at all.
    if (output != nullptr && (focused == nullptr || focused->currentOutput() != output)) {
      const WorkspaceGroup* group = m_targets.desktop.workspaces.groupOn(output);
      const Workspace* workspace = group != nullptr ? group->active() : nullptr;
      focused = workspace != nullptr ? workspace->focusedView() : nullptr;
    }
    return focused != nullptr
        && focused->mapped()
        && focused->onActiveWorkspace()
        && focused->currentOutput() == output
        && (focused->role().scheduledFullscreen() || focused->role().currentFullscreen());
  }

  void HotZones::pushEdge(double dx, double dy, double oldX, double oldY) {
    const double overX = oldX + dx - m_pointer.x;
    const double overY = oldY + dy - m_pointer.y;
    m_edges.release(dx, dy, overX, overY);
    const auto side = hotEdgeSide(dx, dy, overX, overY);
    if (!side) {
      return;
    }
    const HotEdgeConfig& edge = config().hotEdges.edges[static_cast<size_t>(*side)];
    wlr_output_layout* layout = m_targets.outputs.layout();
    wlr_output* output = wlr_output_layout_output_at(layout, m_pointer.x, m_pointer.y);
    if (output == nullptr
        || output != wlr_output_layout_output_at(layout, oldX, oldY)
        || blocked()
        || wlr_seat_pointer_has_grab(m_session.seat.seat())
        || fullscreenBlocks(DesktopOutput::from(output))) {
      m_edges.reset();
      return;
    }
    if (!edge.enabled || !edge.action || (overviewOpen() && !edge.overview)) {
      m_edges.reset(*side);
      return;
    }

    std::vector<OutputBox> boxes;
    size_t referenceIndex = 0;
    for (const DesktopOutput* candidate : m_targets.outputs.all()) {
      wlr_box box{};
      wlr_output_layout_get_box(layout, candidate->wlr(), &box);
      if (box.width <= 0 || box.height <= 0) {
        continue;
      }
      if (candidate->wlr() == output) {
        referenceIndex = boxes.size();
      }
      boxes.push_back({box.x, box.y, box.width, box.height});
    }
    if (adjacentOutputIndex(boxes, referenceIndex, *side, m_pointer.x, m_pointer.y)) {
      m_edges.reset(*side);
      return;
    }

    const bool horizontal = *side == OutputDirection::Left || *side == OutputDirection::Right;
    if (m_edges.push(*side, std::abs(horizontal ? overX : overY), edge.resistancePx)) {
      // The action can reload the configuration that holds it.
      const Keybind triggered = *edge.action;
      m_bindings.execute(triggered);
    }
  }

  void HotZones::cancelCorner() {
    m_cornerPending = false;
    m_cornerTriggered = false;
    m_corner = config().hotCorners.corners.size();
    if (m_cornerTimer != nullptr) {
      wl_event_source_timer_update(m_cornerTimer, 0);
    }
  }

  void HotZones::leaveCorner() {
    if (size_t corner = 0; cornerAction(&corner) == nullptr || corner != m_corner) {
      cancelCorner();
    }
  }

  void HotZones::updateCorner() {
    size_t corner = 0;
    const Keybind* action = cornerAction(&corner);
    if (action == nullptr) {
      cancelCorner();
      return;
    }
    if (corner != m_corner) {
      cancelCorner();
      m_corner = corner;
    }
    m_hover.crossOutput();
    if (m_cornerTriggered) {
      return;
    }
    const int delayMs = config().hotCorners.corners[corner].delayMs;
    if (delayMs == 0) {
      m_cornerTriggered = true;
      const Keybind triggered = *action;
      m_bindings.execute(triggered);
      return;
    }
    if (m_cornerPending) {
      return;
    }
    if (m_cornerTimer == nullptr) {
      m_cornerTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_session.seat.seat()->display), onCornerTimer, this);
      if (m_cornerTimer == nullptr) {
        return;
      }
    }
    m_cornerPending = true;
    wl_event_source_timer_update(m_cornerTimer, delayMs);
  }

  int HotZones::onCornerTimer(void* data) {
    auto* self = static_cast<HotZones*>(data);
    self->m_cornerPending = false;
    size_t corner = 0;
    if (const Keybind* action = self->cornerAction(&corner); action != nullptr && corner == self->m_corner) {
      self->m_cornerTriggered = true;
      const Keybind triggered = *action;
      self->m_bindings.execute(triggered);
    }
    return 0;
  }

} // namespace umbriel
