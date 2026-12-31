#pragma once

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {

  class OverviewCard;

  // A card's copies in its workspace's tile of the spread's strip.
  class CardMiniature {
  public:
    // Shares the capture policy of `window`. Its nodes stay hidden until present().
    CardMiniature(wlr_scene_tree* parent, wlr_scene_node& window);
    ~CardMiniature();
    CardMiniature(const CardMiniature&) = delete;
    CardMiniature& operator=(const CardMiniature&) = delete;

    // Parent of the mirrored surfaces, or null when the scene could not allocate one.
    wlr_scene_tree* content() const { return m_content; }
    void moveTo(wlr_scene_tree* parent);
    void raise();
    void hide();
    // Places the miniature inside `thumb`, derived from where the card's last layout put its surfaces. `output` is the
    // layout box of the output whose desktop the tile shows, at `outputScale`.
    struct Tile {
      wlr_fbox thumb{};
      wlr_box output{};
      double outputScale = 1.0;
      float alpha = 1.0F;
    };
    void present(const OverviewCard& card, const Tile& tile, float dim);

  private:
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_content = nullptr;
    wlr_scene_rect* m_shade = nullptr;
  };

} // namespace umbriel
