#include "workspace/scratchpad_roster.h"

#include "view/view.h"

#include <algorithm>
#include <cstddef>

namespace umbriel {

  namespace {
    // How far a dialog's parent chain is followed. The bound keeps a parent cycle from looping.
    constexpr int kMaxParentDepth = 8;
  } // namespace

  bool openedFrom(const View* view, const View* ancestor) {
    for (int depth = 0; depth < kMaxParentDepth && view != nullptr && view != ancestor; ++depth) {
      view = view->attachment().shellParent();
    }
    return view == ancestor;
  }

  void ScratchpadRoster::add(View& view, std::string_view pad) {
    m_entries.push_back({.view = &view, .pad = std::string(pad)});
  }

  void ScratchpadRoster::reassign(const View* view, std::string_view pad) {
    std::ranges::find(m_entries, view, &Entry::view)->pad = std::string(pad);
  }

  void ScratchpadRoster::remove(const View* view) {
    std::erase_if(m_entries, [view](const Entry& entry) { return entry.view == view; });
  }

  std::string_view ScratchpadRoster::padOf(const View* view) const {
    const auto entry = std::ranges::find(m_entries, view, &Entry::view);
    return entry != m_entries.end() ? std::string_view(entry->pad) : std::string_view{};
  }

  std::string_view ScratchpadRoster::padHolding(const View* view) const {
    return view != nullptr ? padOf(view->attachment().root()) : std::string_view{};
  }

  bool ScratchpadRoster::empty(std::string_view pad) const {
    return !std::ranges::contains(m_entries, pad, &Entry::pad);
  }

  std::vector<View*> ScratchpadRoster::windows(std::string_view pad) const {
    std::vector<View*> windows;
    for (const Entry& entry : m_entries) {
      if (entry.pad == pad) {
        windows.push_back(entry.view);
      }
    }
    return windows;
  }

  bool ScratchpadRoster::ridesWithParent(const View* view, std::string_view pad) const {
    // An attached dialog belongs to no scratchpad of its own: it shows inside its parent.
    const View* parent = view != nullptr && !view->attachment().attached() ? view->attachment().shellParent() : nullptr;
    return parent != nullptr && !pad.empty() && padOf(parent) == pad;
  }

  bool ScratchpadRoster::isMember(const Entry& entry, std::string_view pad) const {
    return entry.pad == pad && entry.view->mapped() && !ridesWithParent(entry.view, pad);
  }

  std::vector<View*> ScratchpadRoster::members(std::string_view pad) const {
    std::vector<View*> members;
    for (const Entry& entry : m_entries) {
      if (isMember(entry, pad)) {
        members.push_back(entry.view);
      }
    }
    return members;
  }

  View* ScratchpadRoster::memberFor(View* view, std::string_view pad) const {
    for (int depth = 0; depth < kMaxParentDepth && ridesWithParent(view, pad); ++depth) {
      view = view->attachment().shellParent();
    }
    return view;
  }

  View* ScratchpadRoster::memberBeside(const View* view, std::string_view pad, int direction) const {
    // Search from the entry itself, so a window that is closing still has its place.
    const auto position = std::ranges::find(m_entries, view, &Entry::view);
    if (position == m_entries.end()) {
      return nullptr;
    }
    const auto count = static_cast<std::ptrdiff_t>(m_entries.size());
    const std::ptrdiff_t start = position - m_entries.begin();
    for (std::ptrdiff_t offset = 1; offset < count; ++offset) {
      const Entry& entry = m_entries[static_cast<size_t>((((start + direction * offset) % count) + count) % count)];
      if (isMember(entry, pad)) {
        return entry.view;
      }
    }
    return nullptr;
  }

  View* ScratchpadRoster::openerOf(const View* view, std::string_view pad) const {
    View* opener = view->attachment().shellParent();
    for (int depth = 0; opener != nullptr && opener != view && depth < kMaxParentDepth; ++depth) {
      if (padOf(opener) == pad) {
        return opener;
      }
      opener = opener->attachment().shellParent();
    }
    return nullptr;
  }

} // namespace umbriel
