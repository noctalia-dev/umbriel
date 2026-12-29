#pragma once

#include "wlr.h"

#include <algorithm>
#include <cmath>

namespace umbriel {
  // Drag offsets are relative to the initial edges. Pressing the outside
  // half of a resize handle must not change the box before the first motion.
  class RegionSelection {
  public:
    wlr_box bounds{};
    wlr_box box{};

    enum class Modifier { None, Released, Held };
    // The stroke grows outward. Keep the inside available for moving small selections.
    static constexpr int kEdgeMargin = 7;
    int outerMargin = kEdgeMargin;

    void press(int x, int y, Modifier modifier, bool right) {
      if (m_dragging || (right && (modifier != Modifier::Held || !near(x, y)))) {
        return;
      }
      m_x = x;
      m_y = y;
      if (right) {
        // The middle third of each axis is inactive. The far edge starts at exactly two thirds.
        const int dx = 3 * (x - box.x);
        const int dy = 3 * (y - box.y);
        m_drag = dx < box.width ? Left : (dx >= 2 * box.width ? Right : 0);
        m_drag |= dy < box.height ? Top : (dy >= 2 * box.height ? Bottom : 0);
        if (m_drag == 0) {
          return;
        }
      } else {
        m_drag = hit(x, y, modifier);
      }
      m_right = right;
      if (m_drag == Draw) {
        box = {x, y, 0, 0};
      }
      m_origin = box;
      m_dragging = true;
    }

    void endDrag() { m_dragging = false; }
    bool draggingWith(bool right) const { return m_dragging && right == m_right; }
    bool adjusting() const { return m_dragging && m_drag != Draw; }
    bool dragging() const { return m_dragging; }

    void move(int dx, int dy) {
      box.x = std::clamp(box.x + dx, bounds.x, bounds.x + bounds.width - box.width);
      box.y = std::clamp(box.y + dy, bounds.y, bounds.y + bounds.height - box.height);
    }

    void motion(int x, int y) {
      if (!m_dragging) {
        return;
      }
      const int dx = x - m_x;
      const int dy = y - m_y;
      if (m_drag == Move) {
        box = m_origin;
        move(dx, dy);
        return;
      }
      int x1 = m_origin.x;
      int x2 = x1 + m_origin.width;
      int y1 = m_origin.y;
      int y2 = y1 + m_origin.height;
      if (m_drag & Left) {
        x1 = std::clamp(x1 + dx, bounds.x, bounds.x + bounds.width);
      }
      if (m_drag & Top) {
        y1 = std::clamp(y1 + dy, bounds.y, bounds.y + bounds.height);
      }
      if (m_drag == Draw || (m_drag & Right)) {
        x2 = std::clamp(x2 + dx, bounds.x, bounds.x + bounds.width);
      }
      if (m_drag == Draw || (m_drag & Bottom)) {
        y2 = std::clamp(y2 + dy, bounds.y, bounds.y + bounds.height);
      }
      box = {std::min(x1, x2), std::min(y1, y2), std::abs(x2 - x1), std::abs(y2 - y1)};
    }

    const char* cursor(int x, int y, Modifier modifier) const {
      switch (m_dragging ? m_drag : hit(x, y, modifier)) {
      case Move:
        return m_dragging ? "grabbing" : "grab";
      case Top:
      case Bottom:
        return "ns-resize";
      case Left:
      case Right:
        return "ew-resize";
      case Top | Left:
      case Bottom | Right:
        return "nwse-resize";
      case Top | Right:
      case Bottom | Left:
        return "nesw-resize";
      default:
        return "crosshair";
      }
    }

  private:
    enum { Draw = 0, Left = 1, Right = 2, Top = 4, Bottom = 8, Move = 16 };
    bool near(int x, int y) const {
      const int dx = x - box.x, dy = y - box.y;
      return !wlr_box_empty(&box)
          && dx >= -outerMargin
          && dy >= -outerMargin
          && dx <= box.width + outerMargin
          && dy <= box.height + outerMargin;
    }
    int hit(int x, int y, Modifier modifier) const {
      if (modifier == Modifier::Held && !wlr_box_empty(&box)) {
        return Move;
      }
      if (modifier != Modifier::None || !near(x, y)) {
        return Draw;
      }
      const int dx = x - box.x, dy = y - box.y;
      int edges = 0;
      if (std::min(dx, box.width - dx) <= kEdgeMargin) {
        edges |= dx < box.width - dx ? Left : Right;
      }
      if (std::min(dy, box.height - dy) <= kEdgeMargin) {
        edges |= dy < box.height - dy ? Top : Bottom;
      }
      return edges == 0 ? Move : edges;
    }
    bool m_dragging = false;
    bool m_right = false;
    int m_drag = Draw;
    int m_x = 0;
    int m_y = 0;
    wlr_box m_origin{};
  };
} // namespace umbriel
