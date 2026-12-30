#pragma once

#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class DesktopOutputs;
  class Layout;
  class PointerHold;
  class View;
  class Workspace;
  class WorkspaceReflow;

  // Where a workspace's layout and state put its windows on the output: the box each one gets, the size its client is
  // asked for, and its place in the scene.
  class TileProjection {
  public:
    TileProjection(
        Workspace& workspace, WorkspaceReflow& reflow, const DesktopOutputs& outputs, const PointerHold& hold
    )
        : m_workspace(workspace), m_reflow(reflow), m_outputs(outputs), m_hold(hold) {}

    TileProjection(const TileProjection&) = delete;
    TileProjection& operator=(const TileProjection&) = delete;

    // The queries read `layout` in place of the workspace's own when it is given.

    // The content box of a tile within `usable`. Maximize-to-edges maps the scrolling strip position back into the
    // unstrutted usable area.
    wlr_box tiledBox(const View* view, const wlr_box& usable, const Layout* layout = nullptr) const;
    wlr_box tiledBox(const View* view, const Layout* layout = nullptr) const;
    // The box a fullscreen view rests in. A member of the scrolling strip keeps its column's position, so scrolling
    // still carries it off-screen.
    wlr_box fullscreenBox(const View* view, const Layout* layout = nullptr) const;
    // Resting tiled or fullscreen slot shifted by the live scrolling presentation offset.
    wlr_box scrolledBox(const View* view, const Layout* layout = nullptr) const;
    // The slot the layout gives `view`, title bar included, shifted by the live scrolling presentation offset.
    wlr_box scrolledSlot(const View* view) const;
    // Tile box (including tab bar reserve) shifted by the live scrolling presentation offset.
    wlr_box scrolledTileBox(const View* view) const;

    // The usable area the last pass placed windows in.
    const wlr_box& lastArea() const { return m_lastArea; }
    // Puts an arranged workspace on the output: windows move to their boxes, clients hear their new sizes. A hidden
    // workspace only tells its clients.
    void present(const wlr_box& usable, bool animate);
    // Places one view in the scene at the box it occupies now.
    void sync(View* view) const;

  private:
    struct SizeRequest {
      View* view;
      int width;
      int height;
    };

    std::vector<SizeRequest> planSizes(const wlr_box& usable, bool animate);
    void placeViews(const wlr_box& usable, bool animate);

    Workspace& m_workspace;
    WorkspaceReflow& m_reflow;
    const DesktopOutputs& m_outputs;
    const PointerHold& m_hold;
    // Floating windows are clamped against it. An arrange whose area is unchanged, such as a focus reveal, must not
    // reposition them.
    wlr_box m_lastArea{};
  };

} // namespace umbriel
