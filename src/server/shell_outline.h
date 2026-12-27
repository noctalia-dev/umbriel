#pragma once

#include <compare>
#include <cstddef>
#include <span>
#include <vector>

namespace umbriel::shellMaterial {

  struct Body {
    double left, top, right, bottom;
    float radii[4]; // TL, TR, BR, BL
    bool concave;
    Body onOutlineGrid() const;
    bool operator==(const Body&) const = default;
  };

  bool touches(const Body& a, const Body& b);

  class Outline {
  public:
    float distance(double x, double y) const;
    std::span<const Body> bends() const { return m_bends; }
    // Expand by effect reach before cropping. Only distances within that reach of the tile matter.
    Outline local(double left, double top, double right, double bottom) const;
    bool operator==(const Outline&) const = default;

  private:
    struct Box {
      double left, top, right, bottom;
      auto operator<=>(const Box&) const = default;
    };
    struct Arc {
      double x, y, dx, dy, radius;
      bool concave;
      bool operator==(const Arc&) const = default;
    };
    double m_width{}, m_height{};
    std::vector<Box> m_fill, m_segments;
    std::vector<Arc> m_arcs;
    std::vector<Body> m_bends;

    friend Outline
    buildOutline(std::span<const Body>, double, double, float, float, std::span<const Body>, std::size_t);
  };

  // Accepted panel rectangles follow the bar bodies. Obstacles limit flares without contributing any coverage.
  Outline buildOutline(
      std::span<const Body> bodies, double width, double height, float frame, float frameRadius,
      std::span<const Body> obstacles = {}, std::size_t panelCount = 0
  );

} // namespace umbriel::shellMaterial
