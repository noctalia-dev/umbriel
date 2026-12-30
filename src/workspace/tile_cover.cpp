#include "workspace/tile_cover.h"

#include "layout/scrolling.h"
#include "view/view.h"
#include "workspace/workspace.h"

namespace umbriel {

  bool TileCover::possible() const {
    return m_workspace.layoutMode() == LayoutMode::Dwindle || m_workspace.layoutMode() == LayoutMode::Master;
  }

  View* TileCover::tile() const {
    if (!possible()) {
      return nullptr;
    }
    for (View* view : m_workspace.allViews()) {
      if (view != nullptr
          && view->placement().tiled()
          && m_workspace.layout().columnOf(view) >= 0
          && (view == m_workspace.layout().maximizedView() || view->maximize().toEdges())) {
        return view;
      }
    }
    return nullptr;
  }

  View* TileCover::fullscreenTile() const {
    if (!possible()) {
      return nullptr;
    }
    for (View* view : m_workspace.allViews()) {
      if (view != nullptr
          && view->placement().tiled()
          && m_workspace.layout().columnOf(view) >= 0
          && view->role().scheduledFullscreen()) {
        return view;
      }
    }
    return nullptr;
  }

  bool TileCover::allows(const View& view) const {
    return !possible()
        || (m_workspace.layout().columnOf(&view) >= 0 && (m_workspace.focusedView() == &view || !refusesUnfocused()));
  }

  bool TileCover::refusesUnfocused() const {
    return possible()
        && m_workspace.focusedView() != nullptr
        && m_workspace.focusedView()->placement().tiled()
        && m_workspace.layout().columnOf(m_workspace.focusedView()) >= 0;
  }

  void TileCover::setMaximized(View& view, bool maximized, bool animate) {
    const bool current = m_workspace.layout().maximizedView() == &view;
    if (maximized && !current && !allows(view)) {
      view.maximize().setState(false);
      return;
    }
    if (current == maximized) {
      view.maximize().setState(maximized);
      return;
    }
    m_workspace.layout().setMaximizedView(maximized ? &view : nullptr);
    if (animate) {
      // Arrange before the window hears of its new state, so the motion starts from the box on screen and owns the
      // presentation from its first frame.
      m_workspace.arrange(true);
    }
    view.maximize().setState(maximized);
    m_workspace.markArrange(animate);
  }

  void TileCover::end() {
    View* covering = tile();
    if (covering == nullptr) {
      return;
    }
    // The tile maximize goes first, so leaving the edges lands on the plain tile.
    if (m_workspace.layout().maximizedView() == covering) {
      m_workspace.layout().setMaximizedView(nullptr);
      m_workspace.markArrange();
    }
    if (covering->maximize().toEdges()) {
      covering->maximize().setToEdges(false);
    }
  }

  void TileCover::endFullscreenOver(const View& view) {
    if (!view.placement().tiled() || m_workspace.layout().columnOf(&view) < 0) {
      return;
    }
    if (View* fullscreen = fullscreenTile(); fullscreen != nullptr && fullscreen != &view) {
      fullscreen->fullscreen().toggle();
    }
  }

  void TileCover::sync() {
    View* covering = tile();
    const View* fullscreen = fullscreenTile();
    const View* maximized = m_workspace.layout().maximizedView();
    const ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    for (View* view : m_workspace.allViews()) {
      if (view == nullptr) {
        continue;
      }
      const bool tile = view->placement().tiled() && m_workspace.layout().columnOf(view) >= 0;
      const bool layoutMaximized =
          scrolling != nullptr ? scrolling->isFullWidth(scrolling->columnOf(view)) : view == maximized;
      // A maximize the layout ended on its own (a resize, a layout switch, a move out of a full-width column) ends on
      // the window as well.
      if (tile && !layoutMaximized && view->role().scheduledMaximized() && !view->maximize().toEdges()) {
        view->maximize().setState(false);
      }
      // A fullscreen tile shows above the covering one, as above any tile, and covers the rest itself.
      view->setLayoutCovered(
          tile
          && !view->role().scheduledFullscreen()
          && ((covering != nullptr && view != covering) || fullscreen != nullptr)
      );
    }
    // Every arrange, not only when it changes: a covered tile leaving fullscreen is raised on its way back to the tiled
    // layer. A frame already on top is not restacked.
    if (covering != nullptr) {
      covering->stacking().raise();
    }
  }

} // namespace umbriel
