#pragma once

#include "config/window_region.h"

#include <cstdint>
#include <functional>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

struct wl_event_loop;
struct wl_event_source;
struct wlr_cursor;

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class View;
  class Workspace;

  // The zone at an output's edge or corner that a dragged floating window would snap to. At an edge shared with another
  // output the zone needs the pointer to dwell, so that windows can still be dragged across.
  class DropZonePreview {
  public:
    struct Zone {
      WindowRegion region{};
      DesktopOutput* output = nullptr;
      // Where the window, title bar included, would go.
      wlr_box box{};
    };

    // `dwelled` runs once the pointer has stayed at a shared edge for long enough.
    DropZonePreview(
        const wlr_cursor& pointer, wl_event_loop* loop, const DesktopOutputs& outputs, std::function<void()> dwelled
    );
    ~DropZonePreview();

    DropZonePreview(const DropZonePreview&) = delete;
    DropZonePreview& operator=(const DropZonePreview&) = delete;

    // Looks for a zone under the pointer, on `output` with `workspace` as the destination.
    const std::optional<Zone>& update(View& view, const Workspace& workspace, DesktopOutput& output);
    // Forgets the zone and the dwell. Returns whether there was a zone.
    bool clear();
    const std::optional<Zone>& zone() const { return m_zone; }

  private:
    // The edges of `output` near the pointer that border on another output.
    uint32_t sharedEdges(const DesktopOutput& output) const;
    static int onDwellTimer(void* data);

    const wlr_cursor& m_pointer;
    wl_event_loop* m_loop;
    const DesktopOutputs& m_outputs;
    std::function<void()> m_dwelled;
    wl_event_source* m_dwellTimer = nullptr;
    std::optional<Zone> m_zone;
    const DesktopOutput* m_dwellOutput = nullptr;
    uint32_t m_dwellEdges = 0;
    bool m_dwellReady = false;
  };

} // namespace umbriel
