#include "layer/material/join.h"

#include "layer/layer_surface.h"
#include "layer/material/region.h"
#include "layer/material/stack.h"
#include "layer/material/surface.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace umbriel::shellMaterial {
  namespace {
    // The bar with the panel attached, when the panel meets the bar's inner edge.
    std::optional<Material> attached(Material bar, const Material& panel) {
      const bool horizontal = bar.edge < 2;
      const bool reverse = bar.edge % 2 != 0;
      const float extent = horizontal ? panel.height : panel.width;
      const float start = horizontal ? panel.x : panel.y;
      const float end = start + (horizontal ? panel.width : panel.height);
      const float origin = horizontal ? bar.x : bar.y;
      const float contact = (horizontal ? bar.y : bar.x) + (reverse ? 0 : (horizontal ? bar.height : bar.width));
      const float near = (horizontal ? panel.y : panel.x) + (reverse ? extent : 0);
      if (panel.depth > extent
          || std::abs(contact - near) > 1
          || end <= origin
          || start >= origin + (horizontal ? bar.width : bar.height)) {
        return std::nullopt;
      }
      if (panel.depth > 0) {
        bar.panel_start = start;
        bar.panel_end = end;
        bar.panel_radius = panel.radius;
        bar.depth = std::max(0.0F, panel.depth + (reverse ? contact - near : near - contact));
      }
      return bar;
    }
  } // namespace

  void joinPanel(const Protocol& protocol, const Canvas& canvas, Entry& lower, std::span<Entry> above) {
    const bool barFirst = lower.source->current().role == Role::Bar;
    for (auto& upper : above) {
      if (upper.node->parent != lower.node->parent) {
        break;
      }
      if (upper.absorbed || upper.layer->captureBlocked() != lower.layer->captureBlocked()) {
        continue;
      }
      auto& bar = barFirst ? lower : upper;
      auto& panel = barFirst ? upper : lower;
      if (bar.source->current().role != Role::Bar
          || panel.source->current().role != Role::Panel
          || panel.source->current().host != bar.source->id()) {
        continue;
      }
      const auto combined = attached(bar.material, panel.material);
      if (!combined) {
        continue;
      }
      if (lower.node->link.next != &upper.node->link) {
        // Only what moves down to the lower surface must be clear.
        Region moved(canvas.width, canvas.height);
        if (barFirst) {
          moved.includePanel(*combined);
        } else {
          moved.include(upper.material);
        }
        if (!unobstructed(protocol, lower.node, upper.node, moved)) {
          continue;
        }
      }
      lower.source = bar.source;
      lower.material = *combined;
      upper.absorbed = true;
      upper.anchor->backing().hide();
      return;
    }
  }

} // namespace umbriel::shellMaterial
