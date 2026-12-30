#pragma once

#include "config/layout.h"
#include "config/window_position.h"
#include "view/floating.h"

#include <array>
#include <cstdint>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class HitTest;
  class Overview;
  class PointerHold;
  class ScratchpadManager;
  class View;
  class Workspace;
  struct ResolvedLayoutConfig;
  struct ResolvedWindowRule;

  // Where a float goes and what it goes back to: its remembered place, the box a maximize or fullscreen restores, and
  // the defaults its rules left for the first time it floats.
  class FloatingGeometry {
  public:
    FloatingGeometry(
        View& view, const DesktopOutputs& outputs, ScratchpadManager& scratchpads, Overview& overview,
        const HitTest& hitTest, const PointerHold& hold
    );

    FloatingGeometry(const FloatingGeometry&) = delete;
    FloatingGeometry& operator=(const FloatingGeometry&) = delete;

    // Keep at least clamp(size / 4, 10, 75) pixels per axis on-screen.
    void clampPosition();
    // keepTitleBarReachable of clampFloatingOrigin for this frame: the origin a floating placement must land at so
    // the window stays grabbable inside `usable`. Restores computed from remembered fractions go through here.
    FloatingPoint grabbableOrigin(FloatingPoint origin, const wlr_box& usable) const;
    // The settle every drag ending runs, released or abandoned: clamp the last
    // position into the grabbable margin, animate there, remember it. Returns
    // where the window landed.
    FloatingPoint settleDrop(int x, int y);
    // clampFloatingPosition for a requested but uncommitted size, snapping an axis the size fills to the full-size box.
    // Animates, settling with the presented size.
    void clampPositionForSize(int width, int height);
    // The current floating size and usable output extent on one axis, as
    // {size, extent}. Detached scratchpads use their assigned output.
    std::optional<std::array<int, 2>> axisBasis(bool width) const;
    // The current floating size as a fraction of its usable output axis.
    std::optional<double> fraction(bool width) const;
    // The fraction of its usable output axis a float fills at full size. The caller guarantees a usable area.
    double fullFraction(bool width) const;
    // Resize a floating view by usable-area fractions. An omitted axis keeps
    // its current pending or committed size.
    bool resizeFractions(
        const std::optional<double>& widthFraction, const std::optional<double>& heightFraction, bool animate = true
    );
    // Edge-anchored floating resize: `edges` names the moving edge and the
    // opposite one stays put, so a positive `delta` (a fraction of the usable
    // extent on that axis) grows the window until the usable extent or the
    // client's size hints stop it. A fullscreen view is left alone.
    void resizeEdge(uint32_t edges, double delta);
    // The home output's usable area.
    wlr_box usableArea() const;
    // The usable area inside the layout struts and the gap plus border margin; `usable` when that leaves nothing.
    wlr_box marginArea(const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    // `usable` less the margin a maximized tile keeps (struts, then gap and border), so the border stays on screen.
    // A client capped below that box by its maximum size keeps the capped size, centered in it.
    wlr_box maximizedBox(const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    // Opening configures use resolved rules before the view's live maximize and title-bar state is installed.
    wlr_box
    maximizedBox(const wlr_box& usable, bool maximizedToEdges, int barHeight, const ResolvedLayoutConfig* layout) const;
    // Put a maximized float back in the box its settings give it now, after a layout, border, strut, or usable area
    // change. Does nothing unless that box moved, so every arrange can ask.
    void refitMaximized();
    // Record the floating position as a fraction of the current usable area,
    // so a cross-output move can land the window proportionally. No-op when tiled.
    void rememberPosition();
    void rememberPosition(FloatingPoint origin);
    void rememberSize(int width, int height) { m_memory.rememberSize(width, height); }
    const FloatingMemory& memory() const { return m_memory; }
    // Re-anchor into the (new) workspace output's usable area. Temporary fallback placement can preserve the saved
    // fraction so a displaced view still remembers its real home geometry. No-op when tiled.
    void restorePosition(bool rememberRestored = true);
    // Where it stands on an output, as fractions of the full `box` of it, which panels do not change.
    std::array<double, 2> outputPosition(const wlr_box& box) const;
    // Back to such a place on `output` at once, kept within reach there.
    void restoreOutputPosition(const std::array<double, 2>& position, const DesktopOutput& output);
    // Center the floating window on its output's usable area. False when not floating.
    bool center();
    // Place the floating window at an anchored position in its output's usable area. False when not floating.
    bool moveTo(const WindowPosition& position);
    // Shift the floating window by logical pixels, clamped to its output's usable area. False when not floating.
    bool moveBy(int deltaX, int deltaY);
    // Move the floating window to one edge of its output's usable area, inside the layout struts, gap and borders, and
    // keep its position on the other axis. False when not floating or already there.
    bool moveToEdge(wlr_edges edge);
    // Floating settings the rules carry, kept in their configured units until the first float transition, when the
    // target usable area is known.
    void setDefaults(const ResolvedWindowRule& rule);
    void setDefaultWidth(const ResolvedWindowRule& rule);
    void setDefaultHeight(const ResolvedWindowRule& rule);
    void setDefaultPosition(const std::optional<WindowPosition>& position) { m_defaults.position = position; }
    // The defaults that can be resolved now, else the given size; each is used once.
    std::array<int, 2> takeDefaultSize(int width, int height);
    std::optional<FloatingPoint> takeDefaultPosition(int width, int height);
    // Moves and sizes a mapped float to what is left of its defaults.
    void applyDefaults();
    void windowUnmapped();

    // Calls `map` on every box a maximize or fullscreen would restore.
    template <typename Map> void mapRestoreBoxes(Map&& map) {
      for (std::optional<wlr_box>* box : {&m_maximizeRestoreBox, &m_fullscreenRestoreBox}) {
        if (*box) {
          map(**box);
        }
      }
    }
    // Size and place a maximized float in `box`, sliding there when `animate`, and remember it as its maximized box.
    void placeMaximized(const wlr_box& box, bool animate);
    std::optional<FloatingPoint> anchoredPosition(
        const wlr_box& usable, const std::optional<WindowPosition>& position = std::nullopt,
        std::optional<std::array<int, 2>> size = std::nullopt
    );
    void place(
        const std::optional<WindowPosition>& position = std::nullopt,
        std::optional<std::array<int, 2>> placementSize = std::nullopt,
        std::optional<NewFloatingPlacement> policy = std::nullopt
    );
    // The normal box to go back to when a fullscreen or a maximize ends.
    const std::optional<wlr_box>& fullscreenRestoreBox() const { return m_fullscreenRestoreBox; }
    void setFullscreenRestoreBox(const std::optional<wlr_box>& box) { m_fullscreenRestoreBox = box; }
    const std::optional<wlr_box>& maximizeRestoreBox() const { return m_maximizeRestoreBox; }
    void setMaximizeRestoreBox(const std::optional<wlr_box>& box) { m_maximizeRestoreBox = box; }

  private:
    struct Defaults {
      std::optional<int> widthPx;
      std::optional<int> heightPx;
      std::optional<double> width;
      std::optional<double> height;
      std::optional<WindowPosition> position;

      explicit operator bool() const { return widthPx || heightPx || width || height || position; }
    };

    // The pointer when a new window on `workspace` may open beside it.
    std::optional<FloatingPoint> placementPointer(const Workspace& workspace, const DesktopOutput& output) const;
    // The content box of a float at full size: `usable` less that margin and the title bar.
    wlr_box fullBox(const wlr_box& usable) const;
    // The box a resize action starts from: the float's target box, or the maximized one when leaving maximize-to-edges,
    // whose own box has no room for the border.
    wlr_box resizeBox(const wlr_box& usable) const;
    // Where `origin` has to move to satisfy the clamp, or nullopt if it already does. `resize` selects
    // clampFloatingOriginForResize over clampFloatingOrigin.
    std::optional<FloatingPoint> clampTarget(FloatingPoint origin, int width, int height, bool resize);

    View& m_view;
    const DesktopOutputs& m_outputs;
    ScratchpadManager& m_scratchpads;
    Overview& m_overview;
    const HitTest& m_hitTest;
    const PointerHold& m_hold;

    std::optional<wlr_box> m_fullscreenRestoreBox;
    std::optional<wlr_box> m_maximizeRestoreBox;
    // The box a maximized float was last placed in, so a refit acts only when its settings moved it.
    wlr_box m_maximizedBox{};
    FloatingMemory m_memory;
    Defaults m_defaults;
  };

} // namespace umbriel
