#pragma once

namespace umbriel {

  class View;
  class Workspace;

  // The tile maximized or fullscreen over the others in Dwindle and Master, whose tiles share the output. Other layouts
  // cover nothing.
  class TileCover {
  public:
    explicit TileCover(Workspace& workspace) : m_workspace(workspace) {}

    TileCover(const TileCover&) = delete;
    TileCover& operator=(const TileCover&) = delete;

    // Whether this layout's tiles can cover each other at all.
    bool possible() const;
    // The tile maximized (either kind) over the others, or nullptr.
    View* tile() const;
    // Whether `view` may maximize (either kind) over the other tiles. A tile never covers the focused tile; with focus
    // on a float or nowhere it may. Always true where nothing covers.
    bool allows(const View& view) const;
    // Whether a tiled window opening without focus would be refused a maximize (either kind) here.
    bool refusesUnfocused() const;
    // The motion starts from the boxes on screen.
    void setMaximized(View& view, bool maximized, bool animate);
    // Ends the covering tile's maximize, both kinds.
    void end();
    // Takes a fullscreen tile covering `view` out of fullscreen, for an explicit focus of a tile under it.
    void endFullscreenOver(const View& view);
    // Marks the tiles under the covering tile, keeps the covering tile on top, and clears the maximize flag of a window
    // the layout no longer maximizes.
    void sync();

  private:
    View* fullscreenTile() const;

    Workspace& m_workspace;
  };

} // namespace umbriel
