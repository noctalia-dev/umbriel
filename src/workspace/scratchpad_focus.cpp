#include "workspace/scratchpad_focus.h"

#include "workspace/scratchpad_roster.h"

#include <algorithm>
#include <cstddef>

namespace umbriel {

  View* stepFrom(const std::vector<View*>& steps, const View* view, int offset) {
    const auto count = static_cast<std::ptrdiff_t>(steps.size());
    const auto current = std::ranges::find(steps, view);
    const std::ptrdiff_t index = current == steps.end() ? 0 : current - steps.begin();
    return steps[static_cast<size_t>((index + offset + count) % count)];
  }

  void ScratchpadFocus::noteSeat(View* view, std::string_view pad) {
    m_seat = view;
    m_pads[std::string(pad)].last = view;
  }

  View* ScratchpadFocus::last(std::string_view pad) const {
    const auto memory = m_pads.find(pad);
    return memory != m_pads.end() ? memory->second.last : nullptr;
  }

  void ScratchpadFocus::removed(const View* view, std::string_view pad) {
    if (m_seat == view) {
      m_seat = nullptr;
    }
    leaving(view, pad);
  }

  void ScratchpadFocus::leaving(const View* view, std::string_view pad) {
    const auto entry = m_pads.find(pad);
    if (entry == m_pads.end()) {
      return;
    }
    Memory& memory = entry->second;
    if (memory.resumeAt == view) {
      memory.resumeAt = m_roster.memberBeside(view, pad, 1);
    }
    if (memory.last != view) {
      return;
    }
    memory.last = m_roster.openerOf(view, pad);
    if (memory.last == nullptr) {
      memory.resumeAt = m_roster.memberBeside(view, pad, 1);
    }
  }

  void ScratchpadFocus::forgetPad(std::string_view pad) {
    if (const auto memory = m_pads.find(pad); memory != m_pads.end()) {
      m_pads.erase(memory);
    }
  }

  void ScratchpadFocus::shown(std::string_view pad) {
    if (const auto memory = m_pads.find(pad); memory != m_pads.end()) {
      memory->second.hiddenByCycle = false;
    }
  }

  View* ScratchpadFocus::cycleTarget(std::string_view pad, const std::vector<View*>& members, int direction) const {
    const auto entry = m_pads.find(pad);
    const Memory memory = entry != m_pads.end() ? entry->second : Memory{};
    if (View* last = m_roster.memberFor(memory.last, pad); std::ranges::contains(members, last)) {
      // A pad dismissed some other way, such as by focusing a window behind it, comes back as it was.
      return memory.hiddenByCycle ? stepFrom(members, last, direction) : last;
    }
    if (std::ranges::contains(members, memory.resumeAt)) {
      // resumeAt is the window after the one that left, so one step back from it is the window before that one.
      return direction > 0 ? memory.resumeAt : stepFrom(members, memory.resumeAt, -1);
    }
    return direction > 0 ? members.front() : members.back();
  }

} // namespace umbriel
