#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class ScratchpadRoster;
  class View;

  // Which window of each scratchpad had focus last, kept while the pad is hidden or focus is elsewhere. The seat's own
  // focus is one window at most, and only while it is in a scratchpad.
  class ScratchpadFocus {
  public:
    explicit ScratchpadFocus(const ScratchpadRoster& roster) : m_roster(roster) {}

    // The scratchpad window holding the seat's focus, or null.
    View* seat() const { return m_seat; }
    void noteSeat(View* view, std::string_view pad);
    void clearSeat() { m_seat = nullptr; }
    // `view` is leaving scratchpads altogether.
    void removed(const View* view, std::string_view pad);

    // The window of `pad` focused last, or null.
    View* last(std::string_view pad) const;
    // Called before `view` leaves `pad`: if it was the window focused last, a dialog hands that over to the nearest
    // window of the scratchpad it was opened from, and any other window clears it and leaves cycling to resume at the
    // member after it.
    void leaving(const View* view, std::string_view pad);
    void forgetPad(std::string_view pad);

    // Cycling hid `pad`, so its next show moves on from the window focused last.
    void hiddenByCycle(std::string_view pad) { m_pads[std::string(pad)].hiddenByCycle = true; }
    void shown(std::string_view pad);
    // The member cycling shows a hidden `pad` with. `members` is not empty.
    View* cycleTarget(std::string_view pad, const std::vector<View*>& members, int direction) const;

  private:
    struct Memory {
      View* last = nullptr;
      // Where cycling resumes once the window focused last has left the pad.
      View* resumeAt = nullptr;
      bool hiddenByCycle = false;
    };

    const ScratchpadRoster& m_roster;
    std::map<std::string, Memory, std::less<>> m_pads;
    View* m_seat = nullptr;
  };

  // The step `offset` places from `view`, wrapping at the ends; counted from the first step when `view` is not one.
  View* stepFrom(const std::vector<View*>& steps, const View* view, int offset);

} // namespace umbriel
