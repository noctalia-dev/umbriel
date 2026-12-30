#pragma once

#include "scene/cheatsheet.h"
#include "scene/config_banner.h"
#include "scene/quit_confirm.h"

#include <functional>

struct wl_event_loop;
struct wlr_scene_tree;

namespace umbriel {
  class DesktopOutputs;
  class ScreenshotSelection;
  class SessionState;

  // Owns the compositor's own overlays (configuration banner, cheatsheet, confirmation dialog) and their stacking, and
  // knows which of them, region selection included, is up.
  class Overlays {
  public:
    // What becomes of the question in the confirmation dialog.
    struct Hooks {
      // A press outside the dialog's own answers.
      std::function<void()> confirmationPressed;
      // The dialog no longer fits any output and disappeared.
      std::function<void()> confirmationLost;
    };

    // Creates the overlays under `parent`, bottom to top: cheatsheet, banner, confirmation.
    Overlays(
        wlr_scene_tree* parent, wl_event_loop* loop, const DesktopOutputs& outputs, const SessionState& session,
        const ScreenshotSelection& selection, Hooks hooks
    );

    Overlays(const Overlays&) = delete;
    Overlays& operator=(const Overlays&) = delete;

    ConfigBanner& banner() { return m_banner; }
    Cheatsheet& cheatsheet() { return m_cheatsheet; }
    QuitConfirm& confirmation() { return m_confirmation; }

    // Re-renders the confirmation for the outputs as they are now.
    void relayoutConfirmation();
    // Screenshot shortcuts leave overlays in place. Only a press that hides the banner is consumed here.
    bool dismissForPress(double lx, double ly, bool screenshotShortcut);
    // Hides the cheatsheet if it is visible; returns whether it was.
    bool hideCheatsheet();
    bool cheatsheetVisible() const { return m_cheatsheet.visible(); }
    bool confirmationVisible() const { return m_confirmation.visible(); }
    // Whether region selection, the confirmation, or the cheatsheet is up.
    bool modalVisible() const;
    // Name of the first overlay on screen (region selection, banner, cheatsheet, confirmation), or nullptr.
    const char* visibleName() const;

  private:
    const ScreenshotSelection& m_selection;
    Hooks m_hooks;
    // The scene teardown destroys their trees.
    Cheatsheet m_cheatsheet;
    ConfigBanner m_banner;
    QuitConfirm m_confirmation;
  };

} // namespace umbriel
