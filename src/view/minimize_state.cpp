#include "view/minimize_state.h"

#include "config/config.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "view/foreign_toplevel.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "view/view_services.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <cstdint>

namespace umbriel {

  MinimizeState::MinimizeState(View& view, const ViewServices& services)
      : m_view(view), m_session(services.session.state), m_events(services.session.events),
        m_seat(services.session.seat), m_overview(services.desktop.overview), m_focus(services.focus),
        m_hold(services.hold), m_pointer(services.pointer) {}

  void MinimizeState::handleRequest(bool minimize) {
    if (!m_view.mapped()) {
      return;
    }
    if (minimize) {
      request();
    } else {
      set(false);
    }
  }

  bool MinimizeState::eligible() const {
    return m_view.mapped()
        && m_view.attachment().parent() == nullptr
        && !m_view.placement().tiled()
        && !m_view.placement().ownPinned()
        && !m_view.inScratchpad()
        && m_view.ownWorkspace() != nullptr;
  }

  bool MinimizeState::request() {
    if (m_minimized) {
      return true;
    }
    if (!eligible()
        || m_view.role().scheduledFullscreen()
        || m_view.role().currentFullscreen()
        || m_hold.moves(&m_view)
        || m_hold.resizes(&m_view)) {
      return false;
    }
    set(true);
    return true;
  }

  void MinimizeState::set(bool minimized) {
    if (m_minimized == minimized) {
      return;
    }
    const View* keyboardView = View::fromSurface(m_seat.surface());
    const bool heldKeyboard = keyboardView != nullptr && keyboardView->attachment().root() == &m_view;
    m_minimized = minimized;
    if (minimized) {
      // Orders minimized windows across the session so the latest one can be restored first.
      static uint64_t nextSerial = 0;
      m_serial = ++nextSerial;
    }
    const auto& animation = config().animation;
    if (animation.enabled && animation.windowsMinimize.enabled && eligible() && m_view.ownWorkspaceShown()) {
      m_view.fade().beginMinimize();
    } else {
      m_view.fade().endMinimize();
    }
    m_view.setNodeEnabled(m_view.mapped() && m_view.ownWorkspaceShown());
    m_view.foreign().setMinimized(minimized);
    m_view.role().setMinimized(minimized);
    if (Overview& overview = m_overview; overview.active()) {
      overview.onViewPresentationChanged(&m_view);
    }
    m_events.changed(StateEvent::Windows);
    m_pointer.hoverInvalidated();
    if (!minimized || m_view.ownWorkspace() == nullptr) {
      return;
    }
    Workspace* workspace = m_view.ownWorkspace();
    if (workspace->focusedView() == &m_view) {
      if (View* replacement = workspace->focusMemory().successorOf(&m_view)) {
        if (workspace->active() && !m_session.hidden()) {
          workspace->focusMemory().handOver(*replacement);
        } else {
          workspace->setFocusedView(replacement);
        }
      } else {
        workspace->setFocusedView(nullptr);
      }
    }
    if (heldKeyboard) {
      // Nothing else on the workspace took the keyboard, so clear it rather than leave it on a hidden window.
      keyboardView = View::fromSurface(m_seat.surface());
      if (keyboardView != nullptr && keyboardView->attachment().root() == &m_view) {
        m_focus.refocus(workspace->group() != nullptr ? workspace->group()->output() : nullptr);
      }
    }
    m_pointer.sceneChanged();
  }

  void MinimizeState::syncEligibility() {
    if (!m_view.mapped()) {
      return;
    }
    const bool offered = eligible();
    if (m_minimized && !offered) {
      set(false);
    }
    m_view.chrome().syncTitleBarButtons();
    m_view.role().offerMinimize(offered);
  }

  void MinimizeState::windowUnmapped() {
    if (!m_minimized) {
      return;
    }
    m_view.fade().endMinimize();
    m_minimized = false;
    m_view.foreign().setMinimized(false);
  }

} // namespace umbriel
