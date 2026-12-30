#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class View;

  // Which windows are in which scratchpad, in the order they joined. A dialog with an entry of its own still shows
  // with the member it was opened from; a regular member is one that does not. An attached dialog has no entry, and the
  // queries that say so answer for the window it lives in.
  class ScratchpadRoster {
  public:
    void add(View& view, std::string_view pad);
    // To another scratchpad, keeping its place.
    void reassign(const View* view, std::string_view pad);
    void remove(const View* view);

    // The scratchpad `view` is entered in, or empty.
    std::string_view padOf(const View* view) const;
    // The same for the window `view` lives in.
    std::string_view padHolding(const View* view) const;
    bool empty(std::string_view pad) const;
    // Every window entered in `pad`, mapped or not.
    std::vector<View*> windows(std::string_view pad) const;
    // The mapped regular members of `pad`.
    std::vector<View*> members(std::string_view pad) const;
    // The regular member of `pad` that `view` belongs to: `view` itself, or for a dialog the member it was opened from.
    View* memberFor(View* view, std::string_view pad) const;
    // The regular member after (`direction` > 0) or before `view`, wrapping at the ends; null when there is no other.
    View* memberBeside(const View* view, std::string_view pad, int direction) const;
    // The nearest window of `pad` that `view` was opened from, or null.
    View* openerOf(const View* view, std::string_view pad) const;

  private:
    struct Entry {
      View* view = nullptr;
      std::string pad;
    };

    bool ridesWithParent(const View* view, std::string_view pad) const;
    bool isMember(const Entry& entry, std::string_view pad) const;

    std::vector<Entry> m_entries;
  };

  // Whether `view` is `ancestor` or was opened from it, directly or not.
  bool openedFrom(const View* view, const View* ancestor);

} // namespace umbriel
