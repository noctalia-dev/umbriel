#pragma once

#include "overview/drag_navigation.h"
#include "workspace/drop_target.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <wayland-server-core.h>

struct wlr_pointer;

namespace umbriel {

  class DesktopOutput;
  class FilmstripNavigation;
  class FilmstripPointer;
  class FocusManager;
  class HintRect;
  class OutputPresentation;
  class OverviewCard;
  class OverviewStage;
  class View;
  class Workspace;
  class WorkspaceGroup;
  struct OverviewHooks;

  // A window's card carried over the filmstrip to another place in the layout. The tile leaves its row while it is
  // held, and the strip and rows under the card keep scrolling by touchpad, wheel and edge.
  class CardDrag {
  public:
    CardDrag(
        OverviewStage& stage, FilmstripNavigation& navigation, const FilmstripPointer& pointer, FocusManager& focus,
        const OverviewHooks& hooks
    );
    ~CardDrag();
    CardDrag(const CardDrag&) = delete;
    CardDrag& operator=(const CardDrag&) = delete;

    bool active() const { return m_card != nullptr; }
    bool carries(const View* view) const;

    // Whether the held card scrolls what is under it near an output's edge. A pointer pan owns motion while it runs.
    bool edgeScrolls() const;

    // Lifts the card, grabbed at a point on it.
    void begin(OverviewCard& card, double lx, double ly);
    void move(double lx, double ly);
    // Lands the window where the card is held, or puts it back when `drop` is false.
    void end(bool drop, bool animate = true);
    // Ends the drag without a drop when its card or output is going away. `closing` is set while the window closes.
    void abandon(bool closing);
    // Forgets the drag without landing anything, for the overview's teardown.
    void reset();
    // The window left the layout, so it is no place to split at.
    void dropTargetGone(const View* view);
    // The window closed: nothing the drag remembers may name it.
    void forget(const View* view);
    // The output is going away.
    void leave(const OutputPresentation& output);
    // Workspaces were added or removed: a row pruned mid-drag must not survive in the drop.
    void dropPrunedRow();
    // Aims again under a stationary pointer, after the rows or the strip moved below the card.
    void refreshTarget();

    // The output the card is held over, when it has workspaces.
    DesktopOutput* output() const;
    // The row on `output` whose strip scrolls under the card, or null.
    Workspace* scrollWorkspace(const DesktopOutput& output) const;
    // Which device scrolls that axis under the held card.
    DragScrollOwner axisOwner(bool vertical) const { return m_axisOwners[vertical ? 1 : 0]; }
    void claimAxis(bool vertical, DragScrollOwner owner);
    void scrollStrip(Workspace& workspace, double position, bool interactive);
    void scrollRows(OutputPresentation& output, double rows);
    // One wheel notch along an axis.
    void scrollNotch(bool vertical, int sign);
    // Whether rows remain in the direction an edge pushes them, and their travel at that speed in world pixels.
    bool canEdgeScrollRows(const DesktopOutput& output, double speedPxPerSec) const;
    void edgeScrollRows(const DesktopOutput& output, double speedPxPerSec, uint32_t elapsedMsec);

    // A button release or cancel can precede the last finger delta, so each touchpad stream that scrolled during a drag
    // is followed through its axis stops, even across overview close and reopen
    // (tests/harness/checks/drag/overview_card_release_mid_axis.sh, overview_card_scroll_cancel.sh).
    void trackStream(wlr_pointer* pointer, bool vertical);
    // Whether the event still belongs to an ended drag and has to be swallowed.
    bool consumeTail(wlr_pointer* pointer, bool vertical, bool stop);

  private:
    struct Stream {
      CardDrag* drag = nullptr;
      wlr_pointer* pointer = nullptr;
      wl_listener m_destroy{};
      static void onDestroy(wl_listener* listener, void* data);
      bool horizontal = false;
      bool vertical = false;
      bool draining = false;
      ~Stream() { wl_list_remove(&m_destroy.link); }
    };
    // Where the dragged tile goes back to without a drop.
    struct Source {
      Workspace* workspace = nullptr;
      int column = -1;
      int row = -1;
      std::optional<DropColumnWidth> width = std::nullopt; // NOLINT(readability-redundant-member-init)
      ColumnHeights heights = {};                          // NOLINT(readability-redundant-member-init)
    };
    // A drop between two previews, which opens a workspace there.
    struct Gap {
      WorkspaceGroup* group = nullptr;
      size_t row = 0;
    };

    void aim();
    void followScroll();
    void finishScrolling(bool drop);
    void settleRows();
    void showHint(OutputPresentation& output, const wlr_box& box, int radius);
    void hideHint();
    void clearDrop();

    // The parts of end(): each moves the released window, `released` being the card's box when it was let go.
    void insertInto(View& view, Workspace& target, const wlr_fbox& released, bool animate);
    void placeFloating(View& view, Workspace& target, const wlr_fbox& released, bool animate);
    void putBack(View& view, const wlr_fbox& released) const;
    void animateFromRelease(View& view, const wlr_fbox& released) const;
    // Where the released card's box sits on the desktop of `workspace`.
    std::optional<wlr_fbox> worldBox(const Workspace& workspace, const wlr_fbox& released) const;

    OverviewStage& m_stage;
    FilmstripNavigation& m_navigation;
    const FilmstripPointer& m_pointer;
    FocusManager& m_focus;
    const OverviewHooks& m_hooks;

    OverviewCard* m_card = nullptr;
    // Last pointer position the drag followed, and where on the card it grabbed.
    double m_x = 0;
    double m_y = 0;
    double m_grabX = 0;
    double m_grabY = 0;
    Source m_source;
    // A dragged card that is a tab carries its whole group.
    LiftedTabGroup m_tabGroup;
    DropTarget m_drop{};
    std::optional<Gap> m_gap;
    std::unique_ptr<HintRect> m_hint;
    std::list<Stream> m_streams;
    std::array<DragScrollOwner, 2> m_axisOwners{};
    bool m_finishing = false;
  };

} // namespace umbriel
