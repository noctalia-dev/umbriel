#pragma once
#include <array>
#include <span>
#include <string>
struct wlr_box;
struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_scene_rect;
namespace umbriel {
  class CaptureOverlay {
  public:
    CaptureOverlay() = default;
    ~CaptureOverlay();
    CaptureOverlay(const CaptureOverlay&) = delete;
    CaptureOverlay& operator=(const CaptureOverlay&) = delete;

    void setVisible(bool visible);
    bool create(wlr_scene_tree* parent);
    bool addOutput(wlr_buffer* image, const wlr_box& box);

    wlr_scene_tree* controls() const { return m_controls; }
    bool createRects(std::span<wlr_scene_rect*> rects, const std::array<float, 4>& color, float opacity, int radius);
    static void place(wlr_scene_rect* rect, int x, int y, int width, int height);
    enum class HintPlacement { Selection, Picker };
    void
    hint(const wlr_box& output, double scale, const std::string& text, const wlr_box& avoid, HintPlacement placement);

  private:
    bool m_hintAtTop = false;
    wlr_scene_tree* m_controls = nullptr;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_images = nullptr;
    wlr_scene_rect* m_panel = nullptr;
    wlr_scene_buffer* m_label = nullptr;
    std::string m_text;
    double m_scale = 0;
    int m_width = 0;
    int m_height = 0;
  };
} // namespace umbriel
