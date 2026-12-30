#include "scene/overlays.h"

#include "scene/screenshot_selection.h"
#include "wlr.h"

#include <utility>

namespace umbriel {

  Overlays::Overlays(
      wlr_scene_tree* parent, wl_event_loop* loop, const DesktopOutputs& outputs, const SessionState& session,
      const ScreenshotSelection& selection, Hooks hooks
  )
      : m_selection(selection), m_hooks(std::move(hooks)),
        m_cheatsheet(outputs, session, wlr_scene_tree_create(parent)),
        m_banner(outputs, loop, wlr_scene_tree_create(parent)), m_confirmation(outputs, wlr_scene_tree_create(parent)) {
  }

  void Overlays::relayoutConfirmation() {
    if (m_confirmation.relayout()) {
      m_hooks.confirmationLost();
    }
  }

  bool Overlays::dismissForPress(double lx, double ly, bool screenshotShortcut) {
    const bool onBanner = m_banner.contains(lx, ly);
    if (screenshotShortcut || (!onBanner && !confirmationVisible())) {
      return false;
    }
    if (confirmationVisible()) {
      m_hooks.confirmationPressed();
    }
    if (onBanner) {
      m_banner.hide();
    }
    return onBanner;
  }

  bool Overlays::hideCheatsheet() {
    if (!cheatsheetVisible()) {
      return false;
    }
    m_cheatsheet.hide();
    return true;
  }

  bool Overlays::modalVisible() const {
    return m_selection.selecting() || confirmationVisible() || cheatsheetVisible();
  }

  const char* Overlays::visibleName() const {
    if (m_selection.selecting()) {
      return "screenshot region";
    }
    if (m_banner.visible()) {
      return "configuration banner";
    }
    if (cheatsheetVisible()) {
      return "cheatsheet";
    }
    if (confirmationVisible()) {
      return "quit confirmation";
    }
    return nullptr;
  }

} // namespace umbriel
