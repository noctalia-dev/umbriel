#include "scene/desktop_chrome.h"

#include "config/config.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/overlays.h"
#include "wlr.h"

#include <utility>

namespace umbriel {

  DesktopChrome::DesktopChrome(wlr_scene* scene, const DesktopOutputs& outputs, Overlays& overlays)
      : m_scene(scene), m_outputs(outputs), m_overlays(overlays),
        m_backdrop(wlr_scene_rect_create(&scene->tree, 0, 0, config().colors.backdrop.data())) {
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_backdrop, 0);
    wlr_scene_node_lower_to_bottom(&m_backdrop->node);
  }

  void DesktopChrome::markDirty(Dirty what) {
    m_dirty |= what;
    // Recording is only useful if a frame follows, so ask for one. Marking work
    // that nothing then flushes would simply never happen.
    for (const DesktopOutput* output : m_outputs.all()) {
      if (output->wlr() != nullptr) {
        wlr_output_schedule_frame(output->wlr());
      }
    }
  }

  void DesktopChrome::flush(Dirty fromOutput) {
    const Dirty pending = fromOutput | std::exchange(m_dirty, Dirty::None);
    if (has(pending, Dirty::Banner)) {
      m_overlays.banner().relayout();
    }
    if (has(pending, Dirty::Backdrop)) {
      updateBackdrop();
    }
    if (has(pending, Dirty::Cheatsheet)) {
      m_overlays.cheatsheet().relayout();
    }
    if (has(pending, Dirty::QuitConfirm)) {
      m_overlays.relayoutConfirmation();
    }
  }

  void DesktopChrome::updateBackdrop() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputs.layout(), nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());
    wlr_scene_rect_set_color(m_backdrop, config().colors.backdrop.data());
    wlr_scene_rect_set_size(m_backdrop, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_backdrop->node, layoutBox.x, layoutBox.y);
    for (DesktopOutput* output : m_outputs.all()) {
      output->markBlurBackgroundDirty();
    }
  }

} // namespace umbriel
