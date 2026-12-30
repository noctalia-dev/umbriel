#pragma once

#include "overview/card_badge.h"
#include "overview/card_controls.h"
#include "overview/card_layout.h"
#include "overview/card_miniature.h"
#include "overview/preview_context.h"
#include "scene/chrome_attachment.h"
#include "scene/surface_blur.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>

struct wlr_scene_border;
struct wlr_scene_shadow;

namespace umbriel {

  class OutputPresentation;
  class View;
  class WindowMirror;
  struct CloseSnapshotCapture;

  // A live miniature of one window: its mirrored surfaces, borders, chrome, shadow and controls, under one scene tree.
  class OverviewCard {
  public:
    struct Parents {
      wlr_scene_tree* cards = nullptr;
      // Holds the strip's miniatures, or null without a strip.
      wlr_scene_tree* miniatures = nullptr;
      // Gives the card an output clip of its own above its fractional transform, for a card that leaves its output.
      bool clipped = false;
    };

    // Null when the scene cannot allocate the card. `committed` runs on every commit of the window's surfaces, once the
    // copies follow it.
    static std::unique_ptr<OverviewCard>
    create(const PreviewContext& context, View& view, const Parents& parents, std::function<void()> committed);
    ~OverviewCard();
    OverviewCard(const OverviewCard&) = delete;
    OverviewCard& operator=(const OverviewCard&) = delete;

    View& view() const { return m_view; }
    const WindowMirror& mirror() const { return *m_mirror; }
    CardBadge& badge() { return m_badge; }
    const CardBadge& badge() const { return m_badge; }
    CardControls& controls() { return m_controls; }
    CardMiniature* miniature() { return m_miniature ? &*m_miniature : nullptr; }

    // The output and workspace row the window is on.
    OutputPresentation& owner() const { return *m_owner; }
    size_t row() const { return m_row; }
    void setRow(size_t row) { m_row = row; }
    void setOwner(OutputPresentation& owner) { m_owner = &owner; }
    // Moves the card's nodes to another output's trees.
    void reparent(const Parents& parents);
    // The card's outermost node, which stacks among the other cards.
    wlr_scene_node* node() const;

    // A drag carries the card: it draws at `x`, `y` over everything else, wherever its window belongs.
    void hold(double x, double y);
    void release() { m_held.reset(); }
    bool held() const { return m_held.has_value(); }
    // The held card's box at `zoom`.
    std::optional<wlr_fbox> heldBox(double zoom) const;

    // Whether the window shows anything a card can draw. The spread also shows windows the desktop does not.
    bool drawable(bool spread) const;
    void hide();
    void layout(const CardLayout& layout);
    // Bounds a clipped card from its next layout on.
    void setClip(const std::optional<wlr_box>& clip) { m_clip = clip; }
    void syncEffects(bool focused, DesktopOutput* output, float scale);
    // The dialogs attached to the window changed.
    void rebuildDialogs();

    bool shown() const;
    const wlr_box& box() const { return m_box; } // content box in layout coordinates
    const wlr_fbox& presentedBox() const { return m_presentedBox; }
    // Hit tests the card, and its close button, as drawn.
    bool contains(double lx, double ly) const;
    bool closesAt(double lx, double ly) const;

    // Copies the card as drawn, clipped to `clip`, for a close animation. Its tree takes the card's place in the stack.
    // Empty when nothing shows.
    std::optional<CloseSnapshotCapture> snapshot(const wlr_box& clip, const std::array<float, 4>& borderColor) const;

  private:
    struct Nodes {
      wlr_scene_tree* clip = nullptr;
      wlr_scene_tree* tree = nullptr;
      // Parent of every mirrored surface, at the card origin: the card's window and overlay slots live here, as they
      // live on the view's surface tree.
      wlr_scene_tree* surfaces = nullptr;
      wlr_scene_border* border = nullptr;
    };
    OverviewCard(const PreviewContext& context, View& view, const Nodes& nodes, wlr_scene_tree* miniatures);

    int layoutBorder(const CardLayout& layout, const ChromeFrame& frame, float opacity);
    // Lays the chrome copies over the view's presented box, or drops them with the view's chrome.
    void layoutChrome(const CardLayout& layout, float opacity);
    void layoutShadow(const CardLayout& layout);
    void hideShadow();
    void destroyShadow();
    int copySurfaces(wlr_scene_tree* parent) const;

    PreviewContext m_context;
    View& m_view;
    OutputPresentation* m_owner = nullptr;
    size_t m_row = 0;
    wlr_scene_tree* m_clipTree = nullptr;
    std::optional<wlr_box> m_clip;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_surfaceTree = nullptr;
    wlr_scene_rect* m_shade = nullptr;
    wlr_scene_border* m_border = nullptr;
    int m_borderPadding = 0; // effect padding the ring was last laid out with, scaled
    SurfaceBlur m_blur;
    // Scaled copy of the view's drop shadow. Its tree lives under `m_tree` or, for a view whose shadow the workspace
    // pools below every tile, under the layout's shadow pool.
    wlr_scene_tree* m_shadowTree = nullptr;
    wlr_scene_shadow* m_shadow = nullptr;
    // Scaled copies of the chrome the view carries beside its borders, such as a tab bar, under `m_tree`.
    std::unique_ptr<ViewChromeAttachment> m_chrome;
    std::unique_ptr<ViewChromeAttachment> m_frame;
    std::optional<CardMiniature> m_miniature;
    std::unique_ptr<WindowMirror> m_mirror;
    CardBadge m_badge;
    CardControls m_controls;
    wlr_box m_box{};
    wlr_fbox m_presentedBox{};
    struct Hold {
      double x = 0;
      double y = 0;
    };
    std::optional<Hold> m_held;
  };

} // namespace umbriel
