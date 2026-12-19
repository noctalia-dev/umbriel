#pragma once

#include <array>
#include <string>

struct wlr_box;
struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_scene_rect;

namespace umbriel {
  // All nodes sit above the frozen outputs and below the session lock.
  class RegionOverlay {
  public:
    RegionOverlay() = default;
    ~RegionOverlay();
    RegionOverlay(const RegionOverlay&) = delete;
    RegionOverlay& operator=(const RegionOverlay&) = delete;

    void hide();
    bool create(wlr_scene_tree* parent);
    bool addOutput(wlr_buffer* image, const wlr_box& box);
    void update(
        const wlr_box& bounds, const wlr_box& selection, const wlr_box& output, double scale, bool confirm, int width,
        int height
    );

  private:
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_images = nullptr;
    std::array<wlr_scene_rect*, 4> m_shade{};
    std::array<wlr_scene_rect*, 4> m_edges{};
    std::array<wlr_scene_rect*, 8> m_handles{};
    wlr_scene_rect* m_panel = nullptr;
    wlr_scene_buffer* m_label = nullptr;
    std::string m_text;
    double m_scale = 0;
    int m_width = 0;
    int m_height = 0;
  };
} // namespace umbriel
