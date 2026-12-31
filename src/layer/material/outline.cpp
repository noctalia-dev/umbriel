#include "layer/material/outline.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <pixman.h>

namespace umbriel::shellMaterial {
  namespace {
    constexpr double kUnits = 256;

    int32_t fixed(double value) {
      return static_cast<int32_t>(
          std::round(std::clamp(value, 0.0, std::numeric_limits<int32_t>::max() / kUnits) * kUnits)
      );
    }

    struct Region {
      pixman_region32_t data{};
      ~Region() { pixman_region32_fini(&data); }
    };

    struct Point {
      double x, y;
      auto operator<=>(const Point&) const = default;
      Point offset(Point direction, double length) const {
        return {x + direction.x * length, y + direction.y * length};
      }
    };

    struct Turn {
      Point direction{}; // From the sharp vertex to the circle center.
      double radius{}, fitted{};
      bool concave{};
    };

    struct Run {
      Point from, to;
      bool perimeter;
      std::size_t next{};
      Turn turn{};

      Point direction() const {
        const auto sign = [](double v) { return v == 0 ? 0.0 : std::copysign(1.0, v); };
        return {sign(to.x - from.x), sign(to.y - from.y)};
      }
      double length() const { return std::abs(to.x - from.x) + std::abs(to.y - from.y); }
    };

    bool clockwise(const Run& a, const Run& b) {
      const auto u = a.direction(), v = b.direction();
      return u.x * v.y > u.y * v.x;
    }

    struct Change {
      bool vertical;
      int32_t line, at;
      int delta;
      auto operator<=>(const Change&) const = default;
    };

    std::vector<Run> boundary(std::span<const pixman_box32_t> boxes, int32_t width, int32_t height) {
      std::vector<Change> changes;
      changes.reserve(boxes.size() * 8);
      for (auto [x1, y1, x2, y2] : boxes) {
        // Positive runs travel right/down. Opposite sides of adjacent pixman bands cancel.
        changes.insert(
            changes.end(),
            {{false, y1, x1, 1},
             {false, y1, x2, -1},
             {false, y2, x1, -1},
             {false, y2, x2, 1},
             {true, x1, y1, -1},
             {true, x1, y2, 1},
             {true, x2, y1, 1},
             {true, x2, y2, -1}}
        );
      }
      std::ranges::sort(changes);
      std::vector<Run> runs;
      int winding = 0;
      int32_t start = 0;
      for (std::size_t i = 0; i < changes.size();) {
        const auto& event = changes[i];
        const int previous = winding;
        do {
          winding += changes[i++].delta;
        } while (i < changes.size()
                 && changes[i].vertical == event.vertical
                 && changes[i].line == event.line
                 && changes[i].at == event.at);
        if (winding == previous) {
          continue;
        }
        if (previous != 0) {
          const auto point = [&](int32_t at) {
            return event.vertical ? Point{event.line / kUnits, at / kUnits} : Point{at / kUnits, event.line / kUnits};
          };
          runs.push_back(
              {point(previous > 0 ? start : event.at), point(previous > 0 ? event.at : start),
               event.line == 0 || event.line == (event.vertical ? width : height)}
          );
        }
        start = event.at;
      }
      std::ranges::sort(runs, {}, &Run::from);
      for (auto& run : runs) {
        auto it = std::ranges::lower_bound(runs, run.to, {}, &Run::from);
        // At a point contact follow the right turn to stay on the same loop.
        if (it + 1 != runs.end() && (it + 1)->from == run.to && !clockwise(run, *it)) {
          ++it;
        }
        run.next = it - runs.begin();
      }
      return runs;
    }

    struct Source {
      Body box;
      double limit;
      bool panel;
      bool hidden{};

      double radius(Point p, bool concave) const {
        if (concave && !box.concave) {
          return 0;
        }
        const bool right = p.x * 2 > box.left + box.right;
        const bool bottom = p.y * 2 > box.top + box.bottom;
        const int index = bottom ? (right ? 2 : 3) : (right ? 1 : 0);
        return std::min<double>(limit, box.radii[index]);
      }
    };

    const Source* contributor(std::span<const Source> sources, Point p, Point along) {
      for (const auto& source : sources) {
        const auto& box = source.box;
        if (p.x >= box.left
            && p.x <= box.right
            && p.y >= box.top
            && p.y <= box.bottom
            && (along.x > 0       ? p.x < box.right
                    : along.x < 0 ? p.x > box.left
                    : along.y > 0 ? p.y < box.bottom
                                  : p.y > box.top)) {
          return &source;
        }
      }
      return nullptr;
    }

    Turn corner(const Run& in, const Run& out, std::span<const Source> sources, double frameRadius) {
      if (in.perimeter && out.perimeter) {
        return {};
      }
      const Point p = out.from;
      const Point a = in.direction(), b = out.direction();
      const bool concave = in.perimeter || out.perimeter || !clockwise(in, out);
      const auto* first = in.perimeter ? nullptr : contributor(sources, p, {-a.x, -a.y});
      const auto* second = out.perimeter ? nullptr : contributor(sources, p, b);
      double radius = frameRadius;
      if (first || second) {
        if (!first || (second && second->panel)) {
          radius = second->radius(p, concave);
        } else if (!second || first->panel) {
          radius = first->radius(p, concave);
        } else {
          radius = std::min(first->radius(p, concave), second->radius(p, concave));
        }
      }
      // At a bare output edge turn toward the empty side, but never stroke the perimeter itself.
      const Point direction = Point{}.offset(a, in.perimeter ? 1 : -1).offset(b, out.perimeter ? -1 : 1);
      return {direction, radius, radius, concave};
    }

    // Distance to the first occupied square in the open quadrant of a flare.
    double clearance(Point p, Point direction, const auto& box) {
      const double x1 = (box.left - p.x) * direction.x, x2 = (box.right - p.x) * direction.x;
      const double y1 = (box.top - p.y) * direction.y, y2 = (box.bottom - p.y) * direction.y;
      if (std::max(x1, x2) <= 0 || std::max(y1, y2) <= 0) {
        return std::numeric_limits<double>::infinity();
      }
      return std::max({0.0, std::min(x1, x2), std::min(y1, y2)});
    }

    void fit(Turn& a, Turn& b, double length) {
      if (a.radius + b.radius > length) {
        const double scale = length / (a.radius + b.radius);
        a.fitted = std::min(a.fitted, a.radius * scale);
        b.fitted = std::min(b.fitted, b.radius * scale);
      }
    }

    void fitTurns(std::span<Run> runs) {
      for (auto& run : runs) {
        auto& a = run.turn;
        if (!run.perimeter) {
          fit(a, runs[run.next].turn, run.length());
        }
        if (!a.concave || !a.radius) {
          continue;
        }
        // Facing flares can share empty space even without an intervening run (bare display edges).
        const auto end = run.from.offset(a.direction, a.radius);
        for (auto& other : runs) {
          if (&other == &run) {
            break;
          }
          auto& b = other.turn;
          if (!b.concave || !b.radius) {
            continue;
          }
          const auto far = other.from.offset(b.direction, b.radius);
          if (std::max(run.from.x, end.x) <= std::min(other.from.x, far.x)
              || std::max(other.from.x, far.x) <= std::min(run.from.x, end.x)
              || std::max(run.from.y, end.y) <= std::min(other.from.y, far.y)
              || std::max(other.from.y, far.y) <= std::min(run.from.y, end.y)) {
            continue;
          }
          const double dx = a.direction.x == b.direction.x ? 0 : std::abs(run.from.x - other.from.x);
          const double dy = a.direction.y == b.direction.y ? 0 : std::abs(run.from.y - other.from.y);
          fit(a, b, std::max(dx, dy));
        }
      }
    }
  } // namespace

  Body Body::onOutlineGrid() const {
    Body box = *this;
    box.left = fixed(left) / kUnits;
    box.top = fixed(top) / kUnits;
    box.right = fixed(right) / kUnits;
    box.bottom = fixed(bottom) / kUnits;
    return box;
  }

  bool touches(const Body& a, const Body& b) {
    if (a.left >= a.right || a.top >= a.bottom || b.left >= b.right || b.top >= b.bottom) {
      return false;
    }
    const double dx = std::min(a.right, b.right) - std::max(a.left, b.left);
    const double dy = std::min(a.bottom, b.bottom) - std::max(a.top, b.top);
    return dx >= 0 && dy >= 0 && (dx > 0 || dy > 0);
  }

  Outline Outline::build(
      std::span<const Body> bars, const OutlineArea& area, std::span<const Body> panels, std::span<const Body> obstacles
  ) {
    Outline outline;
    const auto w = fixed(area.width), h = fixed(area.height);
    outline.m_width = w / kUnits;
    outline.m_height = h / kUnits;
    const auto side = std::min(w, h);
    const auto t = std::min(fixed(area.frame), side / 2 + side % 2);
    std::vector<pixman_box32_t> rectangles;
    rectangles.reserve(bars.size() + panels.size() + 4);
    if (t > 0) {
      if (w - t <= t || h - t <= t) {
        rectangles.push_back({0, 0, w, h});
      } else {
        rectangles.insert(rectangles.end(), {{0, 0, w, t}, {0, h - t, w, h}, {0, t, t, h - t}, {w - t, t, w, h - t}});
      }
    }
    std::vector<Source> sources;
    sources.reserve(bars.size() + panels.size());
    const auto place = [&](const Body& body, bool panel) {
      const auto x1 = fixed(body.left), y1 = fixed(body.top);
      const auto x2 = std::min(w, fixed(body.right)), y2 = std::min(h, fixed(body.bottom));
      if (x1 >= x2 || y1 >= y2 || x2 <= t || y2 <= t || x1 >= w - t || y1 >= h - t) {
        return;
      }
      const double limit = std::min(body.right - body.left, body.bottom - body.top) / 2;
      auto& box = sources.emplace_back(body, limit, panel).box;
      box.left = x1 / kUnits;
      box.top = y1 / kUnits;
      box.right = x2 / kUnits;
      box.bottom = y2 / kUnits;
      rectangles.push_back({x1, y1, x2, y2});
    };
    for (const auto& bar : bars) {
      place(bar, false);
    }
    for (const auto& panel : panels) {
      place(panel, true);
    }
    if (rectangles.empty()) {
      return outline;
    }
    // A contained member cannot change the radius of the edge covering it. Exact ties keep stable id order.
    for (auto& source : sources) {
      const auto& a = source.box;
      source.hidden = std::ranges::any_of(sources, [&](const auto& other) {
        const auto& b = other.box;
        return b.left <= a.left
            && b.top <= a.top
            && b.right >= a.right
            && b.bottom >= a.bottom
            && (&other < &source || b.left < a.left || b.top < a.top || b.right > a.right || b.bottom > a.bottom);
      });
    }
    std::erase_if(sources, [](const Source& source) { return source.hidden; });

    Region region;
    if (!pixman_region32_init_rects(&region.data, rectangles.data(), static_cast<int>(rectangles.size()))) {
      throw std::bad_alloc();
    }
    int count = 0;
    const auto* data = pixman_region32_rectangles(&region.data, &count);
    const std::span<const pixman_box32_t> boxes(data, count);
    outline.m_fill.reserve(boxes.size());
    for (auto [x1, y1, x2, y2] : boxes) {
      outline.m_fill.push_back({x1 / kUnits, y1 / kUnits, x2 / kUnits, y2 / kUnits});
    }
    auto runs = boundary(boxes, w, h);
    for (auto& run : runs) {
      auto& next = runs[run.next];
      auto& turn = next.turn;
      turn = corner(run, next, sources, area.frameRadius);
      if (turn.concave && turn.radius > 0) {
        const auto p = run.to, d = turn.direction;
        turn.radius =
            std::min({turn.radius, d.x > 0 ? outline.m_width - p.x : p.x, d.y > 0 ? outline.m_height - p.y : p.y});
        for (const auto& box : outline.m_fill) {
          turn.radius = std::min(turn.radius, clearance(p, d, box));
        }
        for (const auto& obstacle : obstacles) {
          turn.radius = std::min(turn.radius, clearance(p, d, obstacle) * 0.5);
        }
        turn.fitted = turn.radius;
      }
    }
    fitTurns(runs);
    for (const auto& run : runs) {
      const auto& turn = run.turn;
      const double r = turn.fitted;
      if (r > 0) {
        const auto p = run.from, c = p.offset(turn.direction, r);
        outline.m_arcs.push_back({c.x, c.y, -turn.direction.x, -turn.direction.y, r, turn.concave});
        outline.m_bends.push_back(
            {std::min(p.x, c.x), std::min(p.y, c.y), std::max(p.x, c.x), std::max(p.y, c.y), {}, false}
        );
      }
      const double trim = runs[run.next].turn.fitted;
      if (!run.perimeter && r + trim < run.length()) {
        const auto a = run.from.offset(run.direction(), r), b = run.to.offset(run.direction(), -trim);
        outline.m_segments.push_back({std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)});
      }
    }
    return outline;
  }

  Outline Outline::local(double left, double top, double right, double bottom) const {
    Outline tile;
    tile.m_width = m_width;
    tile.m_height = m_height;
    left = std::clamp(left, 0.0, m_width);
    top = std::clamp(top, 0.0, m_height);
    right = std::clamp(right, 0.0, m_width);
    bottom = std::clamp(bottom, 0.0, m_height);
    const auto intersects = [&](const auto& box) {
      return box.right >= left && box.bottom >= top && box.left <= right && box.top <= bottom;
    };
    const auto crop = [&](const Box& box) {
      return Box{
          std::max(box.left, left), std::max(box.top, top), std::min(box.right, right), std::min(box.bottom, bottom)
      };
    };
    for (const auto& segment : m_segments) {
      if (intersects(segment)) {
        tile.m_segments.push_back(crop(segment));
      }
    }
    std::ranges::sort(tile.m_segments);
    for (std::size_t i = 0; i < m_arcs.size(); ++i) {
      if (intersects(m_bends[i])) {
        tile.m_arcs.push_back(m_arcs[i]);
        tile.m_bends.push_back(m_bends[i]);
      }
    }
    // A notch outside the tile can still split a pixman band. Coalesce after cropping for stable tile equality.
    auto& fill = tile.m_fill;
    std::size_t previous = 0;
    for (std::size_t i = 0; i < m_fill.size();) {
      const auto start = fill.size();
      const double y = m_fill[i].top;
      do {
        const auto& box = m_fill[i++];
        if (intersects(box)) {
          fill.push_back(crop(box));
        }
      } while (i < m_fill.size() && m_fill[i].top == y);
      const auto count = fill.size() - start;
      if (count
          && count == start - previous
          && fill[previous].bottom == fill[start].top
          && std::ranges::equal(
              std::span(fill).subspan(previous, count), std::span(fill).subspan(start),
              [](const Box& a, const Box& b) { return a.left == b.left && a.right == b.right; }
          )) {
        const double end = fill.back().bottom;
        fill.resize(start);
        for (auto j = previous; j < start; ++j) {
          fill[j].bottom = end;
        }
      } else {
        previous = start;
      }
    }
    return tile;
  }

  float Outline::distance(double x, double y) const {
    x = std::clamp(x, 0.0, m_width);
    y = std::clamp(y, 0.0, m_height);
    bool inside = std::ranges::any_of(m_fill, [&](const Box& box) {
      return x >= box.left && x <= box.right && y >= box.top && y <= box.bottom;
    });
    double nearest = 1e18;
    for (const auto& segment : m_segments) {
      const double dx = x - std::clamp(x, segment.left, segment.right);
      const double dy = y - std::clamp(y, segment.top, segment.bottom);
      nearest = std::min(nearest, dx * dx + dy * dy);
    }
    for (const auto& arc : m_arcs) {
      const double u = (x - arc.x) * arc.dx, v = (y - arc.y) * arc.dy;
      const double r = arc.radius;
      if (u >= 0 && v >= 0) {
        const double d = std::sqrt(u * u + v * v) - r;
        if (u <= r && v <= r && d > 0) {
          inside = arc.concave;
        }
        nearest = std::min(nearest, d * d);
      } else {
        const double along = std::max(u, v) - r, across = std::min(u, v);
        nearest = std::min(nearest, along * along + across * across);
      }
    }
    const double d = std::sqrt(nearest);
    return static_cast<float>(inside ? -d : d);
  }

} // namespace umbriel::shellMaterial
