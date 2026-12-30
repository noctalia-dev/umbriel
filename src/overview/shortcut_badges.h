#pragma once

#include "overview/landing.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace umbriel {

  class OutputPresentation;
  class OverviewCard;
  class OverviewStage;

  // The keyboard shortcut every card carries, and what has been typed of one. A window keeps its label for as long as
  // the overview is open.
  class ShortcutBadges {
  public:
    explicit ShortcutBadges(OverviewStage& stage) : m_stage(stage) {}
    ShortcutBadges(const ShortcutBadges&) = delete;
    ShortcutBadges& operator=(const ShortcutBadges&) = delete;

    // The set of cards or their order changed: the next layout labels them again.
    void invalidate() { m_dirty = true; }
    // Labels the cards when something changed. Part of a layout.
    void update();
    // Forgets the typed prefix, and labels again in the next layout.
    void reassign();
    // The window's label goes to whichever card asks next.
    void forget(const View* view);
    void reset();

    bool typing() const { return !m_typed.empty(); }
    void clearTyped();

    // Lands on a window once its label is complete.
    OverviewKeyResult handleKey(uint32_t keysym);

  private:
    struct Assignment {
      const View* view = nullptr;
      std::string label;
    };
    // The cards that get a label, best labels first: by workspace row from the active one outward, then in reading
    // order along the scrolling axis.
    std::vector<OverviewCard*> readingOrder() const;
    static void appendInReadingOrder(const OutputPresentation& output, std::vector<OverviewCard*>& order);
    Assignment* assignmentFor(const View* view);
    void assign(std::span<OverviewCard* const> cards);
    void setLabel(OverviewCard& card, std::string label) const;
    void showTyped();

    OverviewStage& m_stage;
    bool m_dirty = true;
    std::string m_typed;
    std::vector<Assignment> m_assignments;
    size_t m_capacity = 0;
  };

} // namespace umbriel
