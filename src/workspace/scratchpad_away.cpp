#include "workspace/scratchpad_away.h"

#include "scene/desktop_output.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace umbriel {

  void ScratchpadAway::remember(std::string_view pad, const DesktopOutput& home, const std::vector<View*>& windows) {
    if (home.wlr()->name == nullptr || !homeOf(pad).empty()) {
      return;
    }
    Home& saved = m_homes[std::string(pad)];
    saved.output = home.wlr()->name;
    const wlr_box area = home.layoutBox();
    if (area.width <= 0 || area.height <= 0) {
      return;
    }
    for (View* view : windows) {
      saved.positions.push_back({
          .view = view,
          .x = static_cast<double>(view->motion().layoutX() - area.x) / area.width,
          .y = static_cast<double>(view->motion().layoutY() - area.y) / area.height,
      });
    }
  }

  std::string_view ScratchpadAway::homeOf(std::string_view pad) const {
    const auto home = m_homes.find(pad);
    return home != m_homes.end() ? std::string_view(home->second.output) : std::string_view{};
  }

  std::vector<View*> ScratchpadAway::settle(std::string_view pad, const DesktopOutput& home) {
    std::vector<View*> moved;
    const auto saved = m_homes.find(pad);
    if (saved == m_homes.end()) {
      return moved;
    }
    const std::vector<Position> positions = std::move(saved->second.positions);
    m_homes.erase(saved);
    const wlr_box area = home.layoutBox();
    if (area.width <= 0 || area.height <= 0) {
      return moved;
    }
    for (const Position& position : positions) {
      View& view = *position.view;
      if (view.role().scheduledFullscreen()
          || view.role().currentFullscreen()
          || view.maximize().toEdges()
          || view.maximize().floatingMaximized()
          || view.placement().tiled()) {
        continue;
      }
      view.motion().cancel();
      const FloatingPoint restored{
          .x = area.x + static_cast<int>(std::lround(position.x * area.width)),
          .y = area.y + static_cast<int>(std::lround(position.y * area.height)),
      };
      // A wider output scales the fraction past the grabbable margin, so the placement is clamped like any other
      // restore.
      const FloatingPoint origin = view.floatingGeometry().grabbableOrigin(restored, home.usableArea());
      view.motion().setPosition(origin.x, origin.y);
      moved.push_back(&view);
    }
    return moved;
  }

  void ScratchpadAway::reassign(View* view, std::string_view pad) {
    std::optional<Position> kept;
    for (auto& [name, home] : m_homes) {
      if (const auto position = std::ranges::find(home.positions, view, &Position::view);
          position != home.positions.end()) {
        kept = *position;
        home.positions.erase(position);
        break;
      }
    }
    if (const auto home = m_homes.find(pad); kept && home != m_homes.end()) {
      home->second.positions.push_back(*kept);
    }
  }

  void ScratchpadAway::forget(std::string_view pad) {
    if (const auto home = m_homes.find(pad); home != m_homes.end()) {
      m_homes.erase(home);
    }
  }

  void ScratchpadAway::forgetWindow(const View* view) {
    for (auto& [pad, home] : m_homes) {
      std::erase_if(home.positions, [view](const Position& position) { return position.view == view; });
    }
  }

} // namespace umbriel
