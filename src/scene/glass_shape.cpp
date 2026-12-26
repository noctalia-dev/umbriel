// Adapted from trivisa-itihasa/umbriel-glass, patch 0003 by trivisa-itihasa (MIT, see LICENSE).
// https://github.com/trivisa-itihasa/umbriel-glass/tree/7d3983f82752e84a9e8e2fc8819dd49712f90acd
#include "scene/glass_shape.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>
#include <cmath> // IWYU pragma: keep
#include <cstdint>
#include <map>
#include <numeric>
#include <span>
#include <utility>

namespace umbriel {

  namespace {

    using Range = std::pair<int, int>;

    // The first row of a rasterized quarter circle is inset by i = r - sqrt(r - 1/4).
    float radiusFromInset(int inset) {
      const auto i = static_cast<float>(inset);
      return inset > 0 ? i + std::sqrt(i) + 0.5F : 0.0F;
    }

    // The extent shared by the longest run, which is the straight part of the outline.
    Range prevailing(const std::map<Range, int>& lengths) {
      return std::ranges::max_element(
                 lengths, {},
                 [](const auto& entry) { return std::pair{entry.second, entry.first.second - entry.first.first}; }
      )->first;
    }

    Range rowAt(std::span<const pixman_box32_t> rects, int y) {
      Range row{INT32_MAX, INT32_MIN};
      for (const auto& rect : rects) {
        if (rect.y1 <= y && y < rect.y2) {
          row = {std::min(row.first, rect.x1), std::max(row.second, rect.x2)};
        }
      }
      return row;
    }

    Range columnAt(std::span<const pixman_box32_t> rects, int x) {
      Range column{INT32_MAX, INT32_MIN};
      for (const auto& rect : rects) {
        if (rect.x1 <= x && x < rect.x2) {
          column = {std::min(column.first, rect.y1), std::max(column.second, rect.y2)};
        }
      }
      return column;
    }

    GlassBody bodyOf(std::span<const pixman_box32_t> rects, const wlr_box& output) {
      pixman_box32_t extents = rects.front();
      std::vector<int> stops;
      int64_t covered = 0;
      for (const auto& rect : rects) {
        extents = {
            std::min(extents.x1, rect.x1), std::min(extents.y1, rect.y1), std::max(extents.x2, rect.x2),
            std::max(extents.y2, rect.y2)
        };
        stops.insert(stops.end(), {rect.x1, rect.x2});
        covered += static_cast<int64_t>(rect.x2 - rect.x1) * (rect.y2 - rect.y1);
      }
      std::map<Range, int> rows;
      for (int seen = INT32_MIN; const auto& rect : rects) {
        if (rect.y1 != seen) {
          seen = rect.y1;
          rows[rowAt(rects, rect.y1)] += rect.y2 - rect.y1;
        }
      }
      std::ranges::sort(stops);
      stops.erase(std::ranges::unique(stops).begin(), stops.end());
      std::map<Range, int> columns;
      for (size_t i = 0; i + 1 < stops.size(); ++i) {
        columns[columnAt(rects, stops[i])] += stops[i + 1] - stops[i];
      }
      const auto [left, right] = prevailing(rows);
      const auto [top, bottom] = prevailing(columns);

      GlassBody body{};
      body.area = {extents.x1, extents.y1, extents.x2 - extents.x1, extents.y2 - extents.y1};
      body.box = {left, top, right - left, bottom - top};
      if (static_cast<double>(covered) < 0.6 * body.box.width * body.box.height) {
        // A ring or a branching outline has no single body to bend light around.
        body.box = body.area;
        body.flat = true;
        return body;
      }

      const float limit = 0.5F * static_cast<float>(std::min(body.box.width, body.box.height));
      const Range firstRow = rowAt(rects, top), lastRow = rowAt(rects, bottom - 1);
      const Range firstColumn = columnAt(rects, left), lastColumn = columnAt(rects, right - 1);
      // Row and column insets of each corner; a negative one means the outline widens there.
      const std::array<Range, 4> insets{{
          {firstRow.first - left, firstColumn.first - top},
          {right - firstRow.second, lastColumn.first - top},
          {lastRow.first - left, bottom - firstColumn.second},
          {right - lastRow.second, bottom - lastColumn.second},
      }};
      for (size_t i = 0; i < insets.size(); ++i) {
        const auto [row, column] = insets.at(i);
        const uint32_t horizontal = i < 2 ? kEdgeTop : kEdgeBottom;
        const uint32_t vertical = i % 2 == 0 ? kEdgeLeft : kEdgeRight;
        if (row < 0 || column < 0) {
          body.radii[i] = -std::min(limit, radiusFromInset(-std::min(row, column)));
          body.flareEdge = row < 0 ? horizontal : vertical;
        } else {
          body.radii[i] = std::min(limit, radiusFromInset(row));
        }
      }

      const auto& r = body.radii;
      const auto open = [&](uint32_t edge, int a, int b, int c, int d, bool atOutput) {
        // Square corners facing round ones are where a panel meets its bar.
        const bool joined = r[a] == 0 && r[b] == 0 && ((r[c] > 0 && r[d] > 0) || atOutput);
        if (joined || body.flareEdge == edge) {
          body.open |= edge;
        }
      };
      const bool bounded = !wlr_box_empty(&output);
      open(kEdgeTop, 0, 1, 2, 3, bounded && top <= output.y);
      open(kEdgeBottom, 2, 3, 0, 1, bounded && bottom >= output.y + output.height);
      open(kEdgeLeft, 0, 2, 1, 3, bounded && left <= output.x);
      open(kEdgeRight, 1, 3, 0, 2, bounded && right >= output.x + output.width);
      return body;
    }

  } // namespace

  std::vector<GlassBody> glassBodies(const pixman_region32_t& region, const wlr_box& output) {
    int count = 0;
    const pixman_box32_t* rects = pixman_region32_rectangles(const_cast<pixman_region32_t*>(&region), &count);
    // The outline estimator scans a component per distinct row and column. Bound work on client input.
    if (count > 512) {
      return {};
    }
    const std::span<const pixman_box32_t> all(rects, static_cast<size_t>(count));
    // Join rectangles that share an edge. Bands are sorted, so only later rectangles starting by the bottom matter.
    std::vector<size_t> parent(all.size());
    std::ranges::iota(parent, size_t{0});
    const auto root = [&](size_t i) {
      while (parent[i] != i) {
        i = parent[i] = parent[parent[i]];
      }
      return i;
    };
    for (size_t i = 0; i < all.size(); ++i) {
      for (size_t j = i + 1; j < all.size() && all[j].y1 <= all[i].y2; ++j) {
        if (all[j].y1 == all[i].y2 && all[j].x1 < all[i].x2 && all[i].x1 < all[j].x2) {
          parent[root(j)] = root(i);
        }
      }
    }
    std::map<size_t, std::vector<pixman_box32_t>> parts;
    for (size_t i = 0; i < all.size(); ++i) {
      parts[root(i)].push_back(all[i]);
    }
    std::vector<GlassBody> bodies;
    bodies.reserve(parts.size());
    for (const auto& [id, part] : parts) {
      bodies.push_back(bodyOf(part, output));
    }
    // The renderer keeps the first few; the rest draw flat.
    std::ranges::stable_sort(bodies, std::ranges::greater{}, [](const GlassBody& body) {
      return static_cast<int64_t>(body.box.width) * body.box.height;
    });
    if (bodies.size() > kMaxGlassBodies) {
      bodies.resize(kMaxGlassBodies);
    }
    return bodies;
  }

  void fillShapeUniforms(fx_animation_parameters& parameters, const std::vector<GlassBody>* bodies) {
    // One lens, time and two palette uniforms can accompany the four geometry arrays.
    static_assert(FX_UNIFORMS_MAX >= 8 && FX_UNIFORM_FLOATS_MAX >= 4 * kMaxGlassBodies);
    auto* areas = fx_parameters_add_uniform(&parameters, "umbriel_region_area", FX_UNIFORM_VEC4, kMaxGlassBodies);
    auto* boxes = fx_parameters_add_uniform(&parameters, "umbriel_region_box", FX_UNIFORM_VEC4, kMaxGlassBodies);
    auto* radii = fx_parameters_add_uniform(&parameters, "umbriel_region_radii", FX_UNIFORM_VEC4, kMaxGlassBodies);
    auto* edges = fx_parameters_add_uniform(&parameters, "umbriel_region_edges", FX_UNIFORM_VEC4, kMaxGlassBodies);
    if (bodies == nullptr || !areas || !boxes || !radii || !edges) {
      return;
    }
    // Negative width distinguishes a complex region from the ordinary full-surface case.
    areas->floats[2] = -1.0F;
    for (size_t i = 0; i < std::min(kMaxGlassBodies, bodies->size()); ++i) {
      const auto& body = bodies->at(i);
      const auto putBox = [i](fx_uniform& target, const wlr_box& box) {
        target.floats[i * 4] = static_cast<float>(box.x);
        target.floats[i * 4 + 1] = static_cast<float>(box.y);
        target.floats[i * 4 + 2] = static_cast<float>(box.width);
        target.floats[i * 4 + 3] = static_cast<float>(box.height);
      };
      putBox(*areas, body.area);
      if (body.flat) {
        continue;
      }
      putBox(*boxes, body.box);
      std::ranges::copy(body.radii, &radii->floats[i * 4]);
      for (unsigned j = 0; j < 4; ++j) {
        const uint32_t edge = 1U << j;
        edges->floats[i * 4 + j] = body.flareEdge == edge ? 2.0F : (body.open & edge) != 0 ? 1.0F : 0.0F;
      }
    }
  }

} // namespace umbriel
