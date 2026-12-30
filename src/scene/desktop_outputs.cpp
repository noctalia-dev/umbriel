#include "scene/desktop_outputs.h"

#include "scene/desktop_output.h"
#include "wlr.h"

#include <algorithm>

namespace umbriel {

  wlr_output* DesktopOutputs::preferredWlr() const {
    if (m_pointer != nullptr) {
      wlr_output* output = wlr_output_layout_output_at(m_layout, m_pointer->x, m_pointer->y);
      if (output != nullptr && output->enabled) {
        return output;
      }
    }
    // Protocol-disabled outputs leave the layout, while DPMS-off outputs stay
    // mapped. Neither is a live focus, placement, or restoration target.
    const auto it = std::ranges::find_if(m_outputs, [](const auto* output) { return output->wlr()->enabled; });
    return it != m_outputs.end() ? (*it)->wlr() : nullptr;
  }

  DesktopOutput* DesktopOutputs::preferred() const { return DesktopOutput::from(preferredWlr()); }

  DesktopOutput* DesktopOutputs::at(double lx, double ly) const {
    return DesktopOutput::from(wlr_output_layout_output_at(m_layout, lx, ly));
  }

  DesktopOutput* DesktopOutputs::named(std::string_view name) const {
    const auto it = std::ranges::find_if(m_outputs, [name](const auto* output) {
      return output->wlr()->enabled && outputNameMatch(output->identity(), name) != OutputNameMatch::None;
    });
    return it != m_outputs.end() ? *it : nullptr;
  }

  void DesktopOutputs::presentationChanged() const {
    for (DesktopOutput* output : m_outputs) {
      output->presentationChanged();
    }
  }

  wlr_box DesktopOutputs::usableAreaAt(double lx, double ly) const {
    wlr_output* output = wlr_output_layout_output_at(m_layout, lx, ly);
    if (output == nullptr) {
      output = preferredWlr();
    }
    if (const DesktopOutput* desktop = DesktopOutput::from(output)) {
      const wlr_box usable = desktop->usableArea();
      if (usable.width > 0 && usable.height > 0) {
        return usable;
      }
    }

    wlr_box fullArea{};
    wlr_output_layout_get_box(m_layout, output, &fullArea);
    return fullArea;
  }

} // namespace umbriel
