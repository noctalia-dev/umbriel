#pragma once

#include <cstdint>
#include <memory>
#include <vector>

struct wlr_scene_tree;

namespace umbriel {
  class Cheatsheet;
  class ConfigBanner;
  class QuitConfirm;
  class Server;
  struct ConfigDiagnostic;

  // Owns the compositor's own overlays (configuration banner, cheatsheet, confirmation dialog), their scene trees, and
  // how input and frames treat them.
  class Overlays {
  public:
    // Creates the stacking trees under `parent`, bottom to top: cheatsheet, banner, confirmation.
    Overlays(Server& server, wlr_scene_tree* parent);
    ~Overlays();

    Overlays(const Overlays&) = delete;
    Overlays& operator=(const Overlays&) = delete;

    // Builds the overlays once startup has outputs and configuration.
    void start(bool showCheatsheet);
    void showDiagnostics(const std::vector<ConfigDiagnostic>& diagnostics);
    void relayoutBanner();
    void relayoutCheatsheet();
    void relayoutConfirmation();
    // Screenshot shortcuts leave overlays in place. Only a press that hides the banner is consumed here.
    bool dismissForPress(double lx, double ly, uint32_t button);
    // Hides the cheatsheet if it is visible; returns whether it was.
    bool hideCheatsheet();
    // Hides the cheatsheet and the confirmation when the session locks.
    void hideForLock();
    bool cheatsheetVisible() const;
    bool confirmationVisible() const;
    bool permissionVisible() const;
    // Whether region selection, the confirmation, or the cheatsheet is up.
    bool modalVisible() const;
    // Name of the first overlay on screen (region selection, banner, cheatsheet, confirmation), or nullptr.
    const char* visibleName() const;
    // Null before start().
    Cheatsheet* cheatsheet() const { return m_cheatsheet.get(); }
    QuitConfirm* confirmation() const { return m_confirmation.get(); }

  private:
    Server& m_server;
    wlr_scene_tree* m_cheatsheetTree;
    wlr_scene_tree* m_bannerTree;
    wlr_scene_tree* m_confirmationTree;
    // Declared so destruction runs confirmation, cheatsheet, banner.
    std::unique_ptr<ConfigBanner> m_banner;
    std::unique_ptr<Cheatsheet> m_cheatsheet;
    std::unique_ptr<QuitConfirm> m_confirmation;
  };

} // namespace umbriel
