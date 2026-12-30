#pragma once

#include "layout/strip_geometry.h"

#include <array>
#include <cstdint>
#include <optional>

namespace umbriel {

  // The scroll offset of a scrolling strip: where it rests, how a gesture or drag moves it, and which offset the
  // centering policy asks for as focus moves and columns change. Column indices refer to the geometry passed along.
  class StripScroll {
  public:
    double offset() const { return m_offset; }
    bool centeredRest() const { return m_centeredRest; }

    // Set a whole-pixel rest without clamping to the scroll bounds. `centeredRest` preserves an intentional overscroll.
    void set(double offset, bool centeredRest = false);
    // Put the strip back where a snapshot left it, forgetting which column was focused before.
    void restore(double offset, bool centeredRest);
    // Direct manipulation keeps subpixel travel until the input settles on a rest.
    void setInteractive(double offset);
    // Returns true if the presentation needs updating to remove a remainder.
    bool settle();
    int presentationBase() const;
    double presentationOffset() const;
    double consumeReleasedOffset();

    // Keeps the offset within one viewport of the strip's ends, so gesture spring-back stays visible.
    void limitOverscroll(const StripGeometry& strip);
    // The range clamp keeps the offset inside. A centered rest may lie outside [0, maxScroll], but only as far as
    // centering the first or last column does.
    std::array<double, 2> bounds(const StripGeometry& strip) const;
    void clamp(const StripGeometry& strip);

    bool centerColumn(const StripGeometry& strip, int index);
    void reconcileFocusedColumn(const StripGeometry& strip, int index);
    void ensureVisible(const StripGeometry& strip, int index);
    // `previousIndex` is where the column sat before it moved, which is the side focus came from. A move keeps focus,
    // so OnOverflow cannot read an index that no longer holds the column. -1 derives the side from the last focused
    // column.
    void activateColumn(const StripGeometry& strip, int index, int previousIndex);
    // How far, in viewports, activating the column would move the strip.
    double travelToActivate(const StripGeometry& strip, int index) const;
    // Re-applies the centering policy to a column whose extent just changed.
    void reevaluateColumn(const StripGeometry& strip, int index);
    // The same, and moves the column to the viewport's edge even where it is visible already.
    void snapVisible(const StripGeometry& strip, int index);

    // The strip's position around the column, to come back to after it filled the viewport.
    Column::StripRest restAround(const StripGeometry& strip, int index) const;
    void returnToRest(const StripGeometry& strip, int index, const Column::StripRest& rest);

    // How much of the space the column's removal frees is hidden toward the strip's start.
    double hiddenLaneExtent(const StripGeometry& strip, int index) const;
    // Notes that the focused column is the one about to leave.
    void noteRemovalOfFocusedColumn(int index);
    void columnRemoved(int index);
    // A row left a column that still has others.
    void rowRemoved(int index);
    // Re-applies the policy to the survivor of a removed focused column, against the column that took its place.
    void reevaluateAfterRemoval(const StripGeometry& strip, int index);

  private:
    // Which neighbor stands in for the side focus came from. A direction rather than an index: a width change is judged
    // long after the activation that set it, by which time the strip may have gained or lost columns.
    enum class FocusSide : uint8_t { None, FromLeft, FromRight };

    static int focusNeighbor(const StripGeometry& strip, int index, FocusSide side);
    static bool shouldCenter(const StripGeometry& strip, int index, FocusSide side);
    static bool shouldCenterOnOverflow(const StripGeometry& strip, int index, FocusSide side);

    bool setRest(double offset);
    // Side a focus move from the focused column to `index` would come from.
    FocusSide focusSideFrom(const StripGeometry& strip, int index) const;
    // Side an extent change measures its pair from, with no focus move left to read it.
    FocusSide reevaluationSide(const StripGeometry& strip, int index) const;
    double revealTarget(const StripGeometry& strip, int index, bool center, bool force) const;
    // Every reveal differs only in which centering policy applies, and `force` only in whether an already visible
    // column may still be moved.
    void reveal(const StripGeometry& strip, int index, bool center, bool force = false);
    void applyCenteringPolicy(
        const StripGeometry& strip, int index, bool force, std::optional<bool> previousOverflow = std::nullopt
    );

    double m_offset = 0;
    double m_releasedOffset = 0.0;
    int m_interactiveAnchor = 0;
    bool m_interactive = false;
    bool m_centeredRest = false;
    // Whether that rest came from the centering policy rather than from a column-center the user asked for.
    bool m_policyCenteredRest = false;
    // Column the last activation focused, so CenterFocusedColumn::OnOverflow knows which side focus came from.
    int m_lastFocusedColumn = -1;
    // Side that activation came from, so a later width change judges the pair the focus move was judged by.
    FocusSide m_focusSide = FocusSide::None;
    // Set when the focused column itself left the strip, so the survivor is judged once the removal has settled.
    bool m_pendingRemovalReevaluate = false;
    // Column the pending removal took, kept to tell which side the survivor inherits.
    int m_removedFocusedColumn = -1;
  };

} // namespace umbriel
