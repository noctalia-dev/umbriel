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

    struct Label {
      wlr_scene_rect* panel = nullptr;
      wlr_scene_buffer* buffer = nullptr;
      std::string text;
      double scale = 0;
      int width = 0;
      int height = 0;
    };
    struct LabelStyle {
      std::array<float, 4> color;
      const char* font;
      int padding;
    };
    bool createLabel(Label& label, const std::array<float, 4>& color, float opacity, int radius);
    // Empty text hides the label. Returns whether there is a label to place.
    static bool
    setText(Label& label, const std::string& text, const LabelStyle& style, const wlr_box& output, double scale);
    static void placeLabel(const Label& label, int x, int y);

    enum class HintPlacement { Selection, Picker };
    // Returns the box the hint covers, empty while it is hidden.
    wlr_box
    hint(const wlr_box& output, double scale, const std::string& text, const wlr_box& avoid, HintPlacement placement);

  private:
    bool m_hintAtTop = false;
    wlr_scene_tree* m_controls = nullptr;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_images = nullptr;
    Label m_hint;
  };
} // namespace umbriel
