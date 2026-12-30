#pragma once

#include "layout/layout.h"

#include <array>
#include <cstddef>
#include <optional>
#include <vector>

namespace umbriel {

  // One box of the master layout: its rows from top to bottom, their share of its height, and whether they show as
  // tabs.
  struct MasterArea {
    std::vector<View*> views;
    std::vector<double> weights;
    TabState tabs;

    bool empty() const { return views.empty(); }
    int rowOf(const View* view) const;
    // The row on show while the area is tabbed.
    std::optional<size_t> shownTab() const;
    // The window focus entering the area from outside lands on: its shown tab when it is tabbed, else its first row.
    View* entry() const;
    double totalWeight() const;
    // Two rows trade places with their weights; the tab selection stays with its view.
    void swapRows(size_t first, size_t second);
  };

  // What the configuration decides about membership.
  struct MasterRules {
    MasterPosition position = MasterPosition::Left;
    bool newBecomesMaster = false;
    bool newOnTop = true;
    NewTabPosition newTabPosition = NewTabPosition::End;
    // The display an area that fills from empty takes.
    TabState initialTabs;

    bool center() const { return position == MasterPosition::Center; }
  };

  // Which window sits in the master area and which in the stacks, in what order. Row changes keep each area's tab
  // selection on its view.
  class MasterAreas {
  public:
    const MasterArea& master() const { return m_master; }
    const MasterArea& stack() const { return m_stack; }
    // Center mode splits the stack in two: stack() is the left column, this the right one. Always empty with position
    // "left" or "right".
    const MasterArea& secondStack() const { return m_secondStack; }

    bool empty() const { return m_master.empty() && m_stack.empty() && m_secondStack.empty(); }
    // Whether primary extent actions have a boundary to move: the master margins in center mode, both areas otherwise.
    bool widthAdjustable(const MasterRules& rules) const {
      return !m_master.empty() && (rules.center() || !m_stack.empty());
    }
    // The areas in visual order, master centered between both stacks in center mode. Unused slots are null.
    std::array<const MasterArea*, 3> ordered(const MasterRules& rules) const;
    MasterArea* holding(const View* view);
    const MasterArea* holding(const View* view) const;
    // The occupied area at visual index `column`.
    const MasterArea* occupied(int column, const MasterRules& rules) const;
    // The empty stack at the outer gap index `gap` beside a non-empty master area, else null.
    const MasterArea* emptyStackAt(int gap, const MasterRules& rules) const;
    // Where a new stack row goes: the emptier stack in center mode, ties to stack().
    const MasterArea& insertionStack(const MasterRules& rules) const;

    // Replaces every area, promoting a stack row when no master came back.
    void restore(MasterArea master, MasterArea stack, MasterArea secondStack, const MasterRules& rules);
    // Outside center mode the second stack cannot exist, so a reload that leaves center appends it to the stack.
    void foldSecondStack(const MasterRules& rules);

    // Places a new window where the rules send it.
    void insert(View* view, const MasterRules& rules);
    // Places it at `row` of the occupied area `column`, or in the master area of an empty layout. False without such an
    // area.
    bool insertAt(View* view, int column, int row, const MasterRules& rules);
    bool openStack(View* view, int gap, const MasterRules& rules);
    void erase(const View* view);
    // Erases `view` and refills what it leaves: an empty master area from a stack, and balanced stacks from each other.
    void remove(const View* view, const MasterRules& rules);

    // Moves `view` into the area `direction` away.
    bool sendAcross(View* view, int direction, const MasterRules& rules);
    // Pulls the window the area `direction` away shows in beside `view`.
    bool pullAcross(const View* view, int direction, const MasterRules& rules);
    bool swapViews(View* a, View* b);
    // Two occupied areas trade everything they hold.
    bool swapAreas(int from, int to, const MasterRules& rules);
    bool promote(const MasterRules& rules);
    bool demote(const MasterRules& rules);

  private:
    // The const lookups name areas of this object.
    static MasterArea* editable(const MasterArea* area) { return const_cast<MasterArea*>(area); }
    struct Neighbors {
      MasterArea* own = nullptr;
      MasterArea* other = nullptr;
    };
    // The area holding `view` and the slot `direction` away from it. Nothing at either end.
    std::optional<Neighbors> neighbors(const View* view, int direction, const MasterRules& rules);
    // Where a promotion takes its row from: the fuller stack in center mode, ties to m_stack. Null when every stack
    // is empty.
    MasterArea* promotionStack(const MasterRules& rules);

    MasterArea m_master;
    MasterArea m_stack;
    MasterArea m_secondStack;
  };

} // namespace umbriel
