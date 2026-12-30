#pragma once

#include <compare>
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

  // The output an outline is cut from: its logical size, the thickness of its frame and the radius of the frame's hole.
  struct OutlineArea {
    double width, height;
    float frame, frameRadius;
  };

  class Outline {
  public:
    // Obstacles limit flares without contributing any coverage.
    static Outline build(
        std::span<const Body> bars, const OutlineArea& area, std::span<const Body> panels = {},
        std::span<const Body> obstacles = {}
    );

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
  };

} // namespace umbriel::shellMaterial
