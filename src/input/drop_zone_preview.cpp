#include "input/drop_zone_preview.h"

#include "config/config.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/drop_target.h"
#include "workspace/workspace.h"

#include <utility>

namespace umbriel {

  DropZonePreview::DropZonePreview(
      const wlr_cursor& pointer, wl_event_loop* loop, const DesktopOutputs& outputs, std::function<void()> dwelled
  )
      : m_pointer(pointer), m_loop(loop), m_outputs(outputs), m_dwelled(std::move(dwelled)) {}

  DropZonePreview::~DropZonePreview() {
    if (m_dwellTimer != nullptr) {
      wl_event_source_remove(m_dwellTimer);
    }
  }

  bool DropZonePreview::clear() {
    if (m_dwellTimer != nullptr) {
      wl_event_source_timer_update(m_dwellTimer, 0);
    }
    m_dwellOutput = nullptr;
    m_dwellEdges = 0;
    m_dwellReady = false;
    return std::exchange(m_zone, std::nullopt).has_value();
  }

  int DropZonePreview::onDwellTimer(void* data) {
    auto* self = static_cast<DropZonePreview*>(data);
    self->m_dwellReady = true;
    self->m_dwelled();
    return 0;
  }

  uint32_t DropZonePreview::sharedEdges(const DesktopOutput& output) const {
    const wlr_box area = output.layoutBox();
    const auto adjacent = [&](double x, double y) {
      const wlr_output* other = wlr_output_layout_output_at(m_outputs.layout(), x, y);
      return other != nullptr && other != output.wlr();
    };
    uint32_t shared = 0;
    if (m_pointer.x - area.x < kDropZoneEdge && adjacent(area.x - 1, m_pointer.y)) {
      shared |= WLR_EDGE_LEFT;
    }
    if (area.x + area.width - m_pointer.x <= kDropZoneEdge && adjacent(area.x + area.width, m_pointer.y)) {
      shared |= WLR_EDGE_RIGHT;
    }
    if (m_pointer.y - area.y < kDropZoneEdge && adjacent(m_pointer.x, area.y - 1)) {
      shared |= WLR_EDGE_TOP;
    }
    if (area.y + area.height - m_pointer.y <= kDropZoneEdge && adjacent(m_pointer.x, area.y + area.height)) {
      shared |= WLR_EDGE_BOTTOM;
    }
    return shared;
  }

  const std::optional<DropZonePreview::Zone>&
  DropZonePreview::update(View& view, const Workspace& workspace, DesktopOutput& output) {
    const uint32_t shared = sharedEdges(output);
    if (m_dwellOutput != &output || m_dwellEdges != shared) {
      if (m_dwellTimer != nullptr) {
        wl_event_source_timer_update(m_dwellTimer, 0);
      }
      m_dwellOutput = &output;
      m_dwellEdges = shared;
      m_dwellReady = false;
      if (shared != 0) {
        if (m_dwellTimer == nullptr) {
          m_dwellTimer = wl_event_loop_add_timer(m_loop, onDwellTimer, this);
        }
        if (m_dwellTimer != nullptr) {
          wl_event_source_timer_update(m_dwellTimer, kDropZoneDwellMs);
        }
      }
    }

    m_zone.reset();
    const ResolvedLayoutConfig& layout = workspace.layoutConfig();
    const auto hit = dropZoneAt(output.layoutBox(), m_pointer.x, m_pointer.y, m_dwellReady ? 0 : shared);
    // A zone that catches nothing leaves the drop free instead of handing the pointer to a neighboring zone.
    const DropZoneAction action = hit ? layout.stacking.dropZoneActions.forRegion(*hit) : DropZoneAction::None;
    if (action == DropZoneAction::None) {
      return m_zone;
    }
    const int bar = view.chrome().titleBarHeight();
    // A zone that maximizes shows the box the window will take, not the region.
    std::optional<wlr_box> content = action == DropZoneAction::Region
        ? view.region().boxFor(*hit, output.usableArea(), &layout)
        : view.floatingGeometry().maximizedBox(output.usableArea(), action == DropZoneAction::Edges, bar, &layout);
    if (content && content->width > 0 && content->height > 0) {
      content->y -= bar;
      content->height += bar;
      m_zone = Zone{.region = *hit, .output = &output, .box = *content};
    }
    return m_zone;
  }

} // namespace umbriel
