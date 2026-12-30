#pragma once

#include "scene/title_bar_icon.h"

#include <array>
#include <string>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_buffer;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {

  class AppIcons;
  class View;
  struct CardFrame;
  struct CardLayout;

  // The close button, title pill and app icon drawn over a card. They draw unzoomed.
  class CardControls {
  public:
    // The scene nodes go with `parent`.
    CardControls(wlr_scene_tree* parent, View& view, AppIcons& icons)
        : m_parent(parent), m_view(view), m_icons(icons) {}
    CardControls(const CardControls&) = delete;
    CardControls& operator=(const CardControls&) = delete;

    // `badgeHeight` is the shortcut badge's, which shares the card's top row.
    void layout(const CardLayout& layout, const CardFrame& frame, int badgeHeight);
    // Whether the close button takes a press at a point in the card's own coordinates, even while a hover-only glyph is
    // hidden.
    bool closesAt(double x, double y) const;
    // The window's app icon changed.
    void refreshIcon();

  private:
    [[nodiscard]] bool ensureTree();
    int layoutClose(const CardLayout& layout, const CardFrame& frame);
    void renderCaption(int maxWidth, double scale);
    void layoutCaption(const CardLayout& layout, const CardFrame& frame, const wlr_box& pill);
    void layoutIcon(const CardLayout& layout, int width, int top, int bottom, double scale);

    wlr_scene_tree* m_parent = nullptr;
    View& m_view;
    AppIcons& m_icons;
    wlr_scene_tree* m_tree = nullptr;

    wlr_scene_rect* m_closeBackground = nullptr;
    wlr_scene_buffer* m_closeIcon = nullptr;
    std::array<float, 4> m_closeGlyphColor{};
    int m_closeIconPixels = 0;
    TitleBarGlyph m_closeGlyph{};
    wlr_box m_closeBox{}; // layout coordinates
    bool m_closeShown = false;

    wlr_scene_buffer* m_appIcon = nullptr;
    int m_appIconPixels = 0;

    wlr_scene_rect* m_captionBackground = nullptr;
    wlr_scene_buffer* m_caption = nullptr;
    // What the caption was rendered from. Only a caption cut to its width depends on that width: one whose uncut width
    // fits both the old and the new width renders the same.
    std::string m_captionMarkup;
    std::string m_captionFont;
    int m_captionMaxWidth = 0;
    int m_captionUncutWidth = 0;
    double m_captionScale = 0;
  };

} // namespace umbriel
