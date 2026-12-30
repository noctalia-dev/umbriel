#include "layer/material/group.h"

#include "layer/layer_surface.h"
#include "layer/material/join.h"
#include "layer/material/outline.h"
#include "layer/material/region.h"
#include "layer/material/stack.h"
#include "layer/material/surface.h"

#include <algorithm>
#include <vector>

namespace umbriel::shellMaterial {
  namespace {
    void reportFailure(bool shown, const Surface& anchor) {
      if (!shown) {
        wl_client_post_no_memory(anchor.client());
      }
    }

    void drawIndependent(const Canvas& canvas, Entry& entry) {
      auto m = entry.material;
      auto& anchor = *entry.anchor;
      if (entry.source->current().role == Role::Panel) {
        if (m.depth <= 0) {
          anchor.backing().hide();
          return;
        }
        m.detached = true;
        m.reveal = m.depth;
        const bool horizontal = m.edge < 2;
        if (m.depth >= (horizontal ? m.height : m.width)) {
          m.reveal += padding(m, horizontal ? m.shadow_y : m.shadow_x);
        }
        m.depth = 0;
      }
      reportFailure(anchor.backing().show(canvas, entry.layer->scene()->tree, m, anchor.current().opacity), anchor);
    }

    Body panelBody(const Material& m) {
      const bool horizontal = m.edge < 2;
      const float near = horizontal ? m.y : m.x;
      const float start = m.edge % 2 ? near - m.depth : near + (horizontal ? m.height : m.width);
      const float r = std::min({m.panel_radius, m.depth / 2, (m.panel_end - m.panel_start) / 2});
      return horizontal ? Body{m.panel_start, start, m.panel_end, start + m.depth, {r, r, r, r}, true}
                        : Body{start, m.panel_start, start + m.depth, m.panel_end, {r, r, r, r}, true};
    }

    Body visibleBody(const Material& m, bool concave, const Canvas& canvas) {
      return {
          std::max(0.0F, m.x),
          std::max(0.0F, m.y),
          std::min<float>(canvas.width, m.x + m.width),
          std::min<float>(canvas.height, m.y + m.height),
          {m.corners[0], m.corners[1], m.corners[2], m.corners[3]},
          concave
      };
    }

    bool sharesMaterial(const Entry& a, const Entry& b) {
      return a.source->client() == b.source->client() && a.layer->captureBlocked() == b.layer->captureBlocked();
    }

    bool connected(const Entry& a, const Entry& b, const Canvas& canvas) {
      if (!sharesMaterial(a, b)) {
        return false;
      }
      if (a.material.frame || b.material.frame) {
        const auto& rect = a.material.frame ? b.body : a.body;
        const double f = std::max(a.material.frame, b.material.frame);
        return rect.left <= f || rect.top <= f || rect.right >= canvas.width - f || rect.bottom >= canvas.height - f;
      }
      return touches(a.body, b.body);
    }

    Entry* root(Entry& entry) {
      auto* current = &entry;
      while (current != current->group) {
        current->group = current->group->group;
        current = current->group;
      }
      return current;
    }

    // Entries that share one outline, bottom first.
    struct Group {
      std::vector<Entry*> parts;
      std::vector<wlr_scene_node*> nodes;
      std::vector<Body> obstacles;
      Entry* paint = nullptr; // Its colors apply to the whole group.
    };

    Group gather(std::span<Entry> entries, const Entry& id) {
      Group group;
      for (auto& entry : entries) {
        if (entry.group != &id) {
          if (entry.group && !entry.material.frame && sharesMaterial(entry, id)) {
            group.obstacles.push_back(entry.body);
          }
          continue;
        }
        group.nodes.push_back(entry.node);
        group.parts.push_back(&entry);
        auto*& paint = group.paint;
        if (!paint || entry.material.frame || (!paint->material.frame && entry.source->id() < paint->source->id())) {
          paint = &entry;
        }
      }
      return group;
    }

    bool standsAlone(const Group& group, const Canvas& canvas) {
      const auto& rect = group.paint->body;
      return group.parts.size() == 1
          && !group.paint->material.frame
          && rect.left > 0
          && rect.top > 0
          && rect.right < canvas.width
          && rect.bottom < canvas.height;
    }

    // Aligns all coincident endpoints to the same physical edge, including the far side of the frame.
    class Alignment {
    public:
      Alignment(const Canvas& canvas, float frame) : m_canvas(canvas), m_frame(frame) {
        auto* output = canvas.output->output;
        int pixelWidth, pixelHeight;
        wlr_output_transformed_resolution(output, &pixelWidth, &pixelHeight);
        m_width = pixelWidth / static_cast<double>(output->scale);
        m_height = pixelHeight / static_cast<double>(output->scale);
      }

      // The exact logical size, which the canvas rounds up.
      double width() const { return m_width; }
      double height() const { return m_height; }

      Body operator()(Body b) const {
        b.left = snap(b.left, m_canvas.width, m_width);
        b.right = snap(b.right, m_canvas.width, m_width);
        b.top = snap(b.top, m_canvas.height, m_height);
        b.bottom = snap(b.bottom, m_canvas.height, m_height);
        return b;
      }

    private:
      double snap(double value, double logical, double actual) const {
        const double f = m_frame;
        if (logical == actual || value <= f) {
          return value;
        }
        if (value >= logical - f) {
          return value - (logical - actual);
        }
        return f + (value - f) * (actual - 2 * f) / (logical - 2 * f);
      }

      const Canvas& m_canvas;
      float m_frame;
      double m_width, m_height;
    };

    Outline outlineOf(const Group& group, const Material& style, const Alignment& align) {
      auto sources = group.parts;
      std::ranges::sort(sources, {}, [](const Entry* e) { return e->source->id(); });
      std::vector<Body> bars, panels, obstacles;
      for (const auto* part : sources) {
        if (!part->material.frame) {
          bars.push_back(align(part->body));
        }
        if (part->material.depth > 0) {
          panels.push_back(align(panelBody(part->material)));
        }
      }
      for (const auto& obstacle : group.obstacles) {
        obstacles.push_back(align(obstacle));
      }
      return Outline::build(bars, {align.width(), align.height(), style.frame, style.radius}, panels, obstacles);
    }

    // The first part whose backing can also carry the parts up to `end`. Backings may move below their own content,
    // never across a layer or an obstructing surface.
    std::size_t firstCarrier(const Protocol& protocol, const Canvas& canvas, const Group& group, std::size_t end) {
      const auto& parts = group.parts;
      const auto clear = [&](const wlr_scene_node* lower, const Entry* upper) {
        Region moved(canvas.width, canvas.height);
        moved.include(upper->material);
        return unobstructed(protocol, lower, upper->node, moved, group.nodes);
      };
      auto start = end - 1;
      while (start > 0 && parts[start - 1]->node->parent == parts[start]->node->parent) {
        const auto* lower = parts[start - 1]->node;
        if (lower->link.next != &parts[start]->node->link
            && !std::ranges::all_of(std::span(parts).subspan(start, end - start), [&](const Entry* upper) {
                 return clear(lower, upper);
               })) {
          break;
        }
        --start;
      }
      return start;
    }

    // Adds what one part contributes to the shared outline: its own reach and the bends it touches.
    void
    coverPart(Region& clip, const Entry& part, const Outline& outline, const Material& style, const Alignment& align) {
      clip.include(part.material);
      const float dx = padding(style, style.shadow_x), dy = padding(style, style.shadow_y);
      // A flare only touches its bar at the aligned, fixed-point edge.
      const auto b = align(part.body).onOutlineGrid();
      for (const auto& bend : outline.bends()) {
        if (part.material.frame
            || (b.left <= bend.right && b.right >= bend.left && b.top <= bend.bottom && b.bottom >= bend.top)) {
          clip.add(bend.left - dx, bend.top - dy, bend.right + dx, bend.bottom + dy);
        }
      }
    }

    void drawGroup(const Protocol& protocol, const Canvas& canvas, const Group& group) {
      auto style = group.paint->material;
      style.x = style.y = style.width = style.height = style.depth = 0;
      style.edge = 0;
      std::ranges::fill(style.corners, 0.0F);
      const Alignment align(canvas, style.frame);
      const auto outline = outlineOf(group, style, align);
      Region assigned(canvas.width, canvas.height);
      for (auto end = group.parts.size(); end > 0;) {
        const auto start = firstCarrier(protocol, canvas, group, end);
        const auto carried = std::span(group.parts).subspan(start, end - start);
        const auto& carrier = *carried.front();
        end = start;
        for (const auto* part : carried.subspan(1)) {
          part->anchor->backing().hide();
        }
        Region clip(canvas.width, canvas.height);
        for (const auto* part : carried) {
          coverPart(clip, *part, outline, style, align);
        }
        if (canvas.output->output->scale < 0.5F) {
          // One logical pixel of padding no longer covers the half physical pixel of antialiasing.
          wlr_region_expand(&clip.pixels(), &clip.pixels(), 1);
        }
        if (start && style.frame && carrier.node->parent != group.paint->node->parent) {
          clip.intersectInterior(static_cast<int>(style.frame));
          for (const auto* part : carried) {
            const auto& b = part->body;
            clip.add(b.left, b.top, b.right, b.bottom);
          }
        }
        clip.subtract(assigned);
        auto& anchor = *carrier.anchor;
        if (clip.empty()) {
          anchor.backing().hide();
          continue;
        }
        const float opacity = anchor.current().opacity;
        reportFailure(
            anchor.backing().showOutline(canvas, carrier.layer->scene()->tree, style, opacity, outline, clip), anchor
        );
        if (start) {
          assigned.unite(clip);
        }
      }
    }
  } // namespace

  void drawEntries(const Protocol& protocol, const Canvas& canvas, std::span<Entry> entries) {
    for (std::size_t i = 0; i < entries.size(); ++i) {
      auto& entry = entries[i];
      if (entry.absorbed) {
        continue;
      }
      const auto role = entry.source->current().role;
      if (role == Role::Bar || role == Role::Panel) {
        joinPanel(protocol, canvas, entry, entries.subspan(i + 1));
      }
      const auto corners = entry.source->current().corners;
      if (corners == Corners::Explicit) {
        drawIndependent(canvas, entry);
        continue;
      }
      auto& m = entry.material;
      if (m.frame) {
        m.frame = std::min(m.frame, 0.5F * static_cast<float>(std::min(canvas.width, canvas.height)));
      } else {
        entry.body = visibleBody(m, corners == Corners::Automatic, canvas);
        if (entry.body.right <= entry.body.left || entry.body.bottom <= entry.body.top) {
          entry.anchor->backing().hide();
          continue;
        }
      }
      entry.group = &entry;
      for (auto& previous : entries.first(i)) {
        if (previous.group && connected(previous, entry, canvas)) {
          root(previous)->group = &entry;
        }
      }
    }
    for (auto& entry : entries) {
      if (entry.group) {
        entry.group = root(entry);
      }
    }
    for (auto& entry : entries) {
      if (entry.group != &entry) {
        continue;
      }
      const auto group = gather(entries, entry);
      if (standsAlone(group, canvas)) {
        drawIndependent(canvas, *group.paint);
      } else {
        drawGroup(protocol, canvas, group);
      }
    }
  }

} // namespace umbriel::shellMaterial
