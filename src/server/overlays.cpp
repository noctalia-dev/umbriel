#include "server/overlays.h"

#include "config/config_diag.h"
#include "config/keybind.h"
#include "input/cursor.h"
#include "scene/cheatsheet.h"
#include "scene/config_banner.h"
#include "scene/quit_confirm.h"
#include "scene/screenshot_selection.h"
#include "server/permissions.h"
#include "server/server.h"
#include "wlr.h"

namespace umbriel {

  Overlays::Overlays(Server& server, wlr_scene_tree* parent)
      : m_server(server), m_cheatsheetTree(wlr_scene_tree_create(parent)), m_bannerTree(wlr_scene_tree_create(parent)),
        m_confirmationTree(wlr_scene_tree_create(parent)) {}

  // The trees stay: the scene teardown destroys them.
  Overlays::~Overlays() = default;

  void Overlays::start(bool showCheatsheet) {
    m_banner = std::make_unique<ConfigBanner>(m_server, m_bannerTree);
    m_cheatsheet = std::make_unique<Cheatsheet>(m_server, m_cheatsheetTree);
    if (showCheatsheet) {
      m_cheatsheet->showOnStartup();
    }
    m_confirmation = std::make_unique<QuitConfirm>(m_server, m_confirmationTree);
  }

  void Overlays::showDiagnostics(const std::vector<ConfigDiagnostic>& diagnostics) { m_banner->show(diagnostics); }

  void Overlays::relayoutBanner() {
    if (m_banner != nullptr) {
      m_banner->relayout();
    }
  }

  void Overlays::relayoutCheatsheet() {
    if (m_cheatsheet != nullptr) {
      m_cheatsheet->relayout();
    }
  }

  void Overlays::relayoutConfirmation() {
    if (m_confirmation != nullptr
        && m_confirmation->relayout()
        && m_confirmation->kind() == QuitConfirm::Kind::GlobalShortcuts) {
      m_server.permissions().failGlobalShortcuts();
    }
  }

  bool Overlays::dismissForPress(double lx, double ly, uint32_t button) {
    const bool onBanner = m_banner && m_banner->contains(lx, ly);
    if (!onBanner && !confirmationVisible()) {
      return false;
    }
    if (m_server.cursor()->grab().isPassthrough()) {
      const auto modifiers = m_server.bindings().modifiers();
      if (isScreenshotBind(m_server.bindings().matchMouse(button, modifiers))
          || isScreenshotBind(m_server.bindings().matchMouse(button, modifiers, true))) {
        return false;
      }
    }
    // A stray click must not deny desktop control; only Escape does.
    if (confirmationVisible() && m_confirmation->kind() != QuitConfirm::Kind::InputEmulation) {
      m_server.permissions().dismissConfirmation();
    }
    if (onBanner) {
      m_banner->hide();
    }
    return onBanner;
  }

  bool Overlays::hideCheatsheet() {
    if (!cheatsheetVisible()) {
      return false;
    }
    m_cheatsheet->hide();
    return true;
  }

  void Overlays::hideForLock() {
    if (m_cheatsheet != nullptr) {
      m_cheatsheet->hide();
    }
    if (m_confirmation != nullptr) {
      m_confirmation->hide();
    }
  }

  bool Overlays::modalVisible() const {
    return m_server.screenshotSelection().selecting() || confirmationVisible() || cheatsheetVisible();
  }

  bool Overlays::cheatsheetVisible() const { return m_cheatsheet != nullptr && m_cheatsheet->visible(); }

  bool Overlays::confirmationVisible() const { return m_confirmation != nullptr && m_confirmation->visible(); }

  bool Overlays::permissionVisible() const {
    return confirmationVisible() && m_confirmation->kind() != QuitConfirm::Kind::SessionQuit;
  }

  const char* Overlays::visibleName() const {
    if (m_server.screenshotSelection().selecting()) {
      return "screenshot region";
    }
    if (m_banner != nullptr && m_banner->visible()) {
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
