#include "layer/material/mask.h"

#include "wlr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <drm_fourcc.h>
#include <memory>
#include <numbers>
#include <tuple>

namespace umbriel::shellMaterial {
  namespace {
    constexpr int kTile = 256;
    using Texture = std::unique_ptr<wlr_texture, decltype(&wlr_texture_destroy)>;

    struct Kernel {
      float scale, border, dx, dy, reach;
      bool shadow;
      bool operator==(const Kernel&) const = default;
    };

    std::uint8_t channel(float value) {
      return static_cast<std::uint8_t>(std::clamp(value, 0.0F, 1.0F) * 255.0F + 0.5F);
    }

    Texture rasterize(wlr_renderer* renderer, const Outline& outline, const Kernel& k, const wlr_box& box) {
      std::array<std::uint32_t, kTile * kTile> pixels;
      auto* dst = pixels.data();
      const double step = 1.0 / k.scale;
      const float support = k.reach > 0 ? k.reach * k.scale : 0.5F;
      const float inset = k.border * k.scale + 0.5F;
      for (int row = 0; row < box.height; ++row) {
        const double y = (box.y + row + 0.5) * step;
        for (int col = 0; col < box.width;) {
          const double x = (box.x + col + 0.5) * step;
          const float d = outline.distance(x, y) * k.scale;
          const float coverage = std::clamp(0.5F - d, 0.0F, 1.0F);
          const float stroke = coverage - std::clamp(0.5F - d - k.border * k.scale, 0.0F, 1.0F);
          float shadow = 0;
          // Distance bounds the run to the next nonconstant pixel, including the shifted shadow edge.
          float run = d < 0 ? -d - inset : d - 0.5F;
          if (coverage < 1 && k.shadow) {
            const float shifted = outline.distance(x - k.dx, y - k.dy) * k.scale;
            run = std::min(run, std::abs(shifted) - support);
            if (k.reach == 0) {
              shadow = 0.5F - shifted;
            } else if (shifted <= support) {
              shadow = 0.5F * std::erfc(shifted * std::numbers::sqrt2_v<float> / support);
              if (shifted < 0) {
                run = std::min(run, -shifted - 2 * support);
              }
            }
          }
          const int count = static_cast<int>(std::clamp(run, 1.0F, static_cast<float>(box.width - col)));
          const std::uint32_t value =
              0xff000000U | (channel(shadow) << 16) | (channel(stroke) << 8) | channel(coverage);
          dst = std::fill_n(dst, count, value);
          col += count;
        }
      }
      return {
          wlr_texture_from_pixels(renderer, DRM_FORMAT_ABGR8888, 4 * box.width, box.width, box.height, pixels.data()),
          wlr_texture_destroy
      };
    }
  } // namespace

  struct OutlineMask::Tile {
    wlr_box box;
    Kernel kernel;
    Outline shape;
    Texture texture;
  };

  OutlineMask::OutlineMask() = default;
  OutlineMask::~OutlineMask() = default;

  bool OutlineMask::update(
      wlr_output* output, const Outline& outline, const pixman_region32_t& clip, fx_shell_material& material,
      pixman_region32_t& damage
  ) {
    const double s = output->scale;
    const Kernel kernel{output->scale,     material.border_width,    material.shadow_x,
                        material.shadow_y, material.shadow_softness, material.shadow_alpha > 0};
    const double pad = 1.0 / s + std::max(kernel.border, kernel.reach * 2);
    const double dx = pad + std::abs(kernel.dx), dy = pad + std::abs(kernel.dy);
    int width, height;
    wlr_output_transformed_resolution(output, &width, &height);
    std::vector<Tile> next;
    next.reserve(m_tiles.size());
    auto old = m_tiles.begin();
    for (int y = 0; y < height; y += kTile) {
      for (int x = 0; x < width; x += kTile) {
        const wlr_box box{x, y, std::min(kTile, width - x), std::min(kTile, height - y)};
        const double left = x / s, top = y / s, right = (x + box.width) / s, bottom = (y + box.height) / s;
        const pixman_box32_t bounds{
            static_cast<int>(std::floor(left)), static_cast<int>(std::floor(top)), static_cast<int>(std::ceil(right)),
            static_cast<int>(std::ceil(bottom))
        };
        if (pixman_region32_contains_rectangle(&clip, &bounds) == PIXMAN_REGION_OUT) {
          continue;
        }
        auto local = outline.local(left - dx, top - dy, right + dx, bottom + dy);
        while (old != m_tiles.end() && std::tie(old->box.y, old->box.x) < std::tie(y, x)) {
          ++old;
        }
        if (old != m_tiles.end()
            && wlr_box_equal(&old->box, &box)
            && old->kernel == kernel
            && old->texture->renderer == output->renderer
            && old->shape == local) {
          next.push_back(std::move(*old++));
          continue;
        }
        auto texture = rasterize(output->renderer, local, kernel, box);
        if (!texture
            || !pixman_region32_union_rect(
                &damage, &damage, bounds.x1, bounds.y1, bounds.x2 - bounds.x1, bounds.y2 - bounds.y1
            )) {
          return false;
        }
        next.push_back({box, kernel, std::move(local), std::move(texture)});
      }
    }
    m_tiles.swap(next);
    m_view.clear();
    m_view.reserve(m_tiles.size());
    for (const auto& tile : m_tiles) {
      m_view.push_back({tile.box, tile.texture.get()});
    }
    material.tiles = m_view.data();
    material.tile_count = m_view.size();
    return true;
  }
} // namespace umbriel::shellMaterial
