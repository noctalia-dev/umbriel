#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

struct wlr_scene_buffer;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {

  class DesktopOutput;
  struct CardFrame;
  struct CardLayout;

  // A card's keyboard shortcut, drawn as a keycap in its corner.
  class CardBadge {
  public:
    // The scene nodes go with `parent`.
    explicit CardBadge(wlr_scene_tree* parent) : m_parent(parent) {}
    CardBadge(const CardBadge&) = delete;
    CardBadge& operator=(const CardBadge&) = delete;

    const std::string& label() const { return m_label; }
    int height() const { return m_height; }
    // Labels the card, drawn for `output`; an empty label removes the badge.
    void setLabel(std::string label, const DesktopOutput& output);
    // Marks the first `count` characters as typed; empty hides a badge the typed prefix rules out.
    void setTyped(std::optional<size_t> count, const DesktopOutput& output);
    void layout(const CardLayout& layout, const CardFrame& frame);

  private:
    void render(const DesktopOutput& output);

    wlr_scene_tree* m_parent = nullptr;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_rect* m_rect = nullptr;
    wlr_scene_buffer* m_text = nullptr;
    int m_width = 0;
    int m_height = 0;
    std::array<float, 4> m_background{};
    std::string m_label;
    std::optional<size_t> m_typed = 0;
  };

} // namespace umbriel
