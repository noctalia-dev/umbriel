#include "core/log.h"
#include "core/process.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "lock/locked_hint.h"
#include "lock/session_lock.h"
#include "output/handoff.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/ipc.h"
#include "server/overlays.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <memory>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

  } // namespace

  const char* Server::lockHintOwner() const {
    if (m_lockedHint == nullptr) {
      return "none";
    }
    return m_lockedHint->active() ? "umbriel" : "desktop";
  }

  void Server::setLockState(LockState state) {
    if (m_lockState == state) {
      return;
    }
    if (state == LockState::Pending) {
      ++m_lockCycle;
    }
    m_lockState = state;
    if (m_ipc != nullptr) {
      m_ipc->notifySessionLockChanged();
    }
  }

  bool Server::requestSessionLock(std::string* error) {
    if (m_lockState != LockState::Unlocked) {
      return true;
    }
    if (m_stopping
        || !m_greeter.start(m_display, resolveExecutable("pollen-greeter"), GreeterProcess::Mode::Lock, [this] {
             kLog.error("greeter exited before securing the session");
             setLockState(LockState::Unlocked);
           })) {
      if (error != nullptr) {
        *error = "session lock unavailable";
      }
      kLog.error("cannot launch pollen-greeter");
      return false;
    }
    setLockState(LockState::Pending);
    return true;
  }

  void Server::onNewSessionLock(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_newSessionLock);
    self->beginSessionLock(static_cast<wlr_session_lock_v1*>(data));
  }

  void Server::beginSessionLock(wlr_session_lock_v1* lock) {
    if (m_stopping || m_sessionLock != nullptr || !m_greeter.accept(wl_resource_get_client(lock->resource))) {
      kLog.info("denying session lock; one is already active");
      wlr_session_lock_v1_destroy(lock);
      return;
    }

    if (m_lockState == LockState::Unlocked) {
      setLockState(LockState::Pending);
    }
    m_screenshots.cancel();
    m_permissions->failGlobalShortcuts();
    if (m_globalShortcuts != nullptr) {
      m_globalShortcuts->suspend();
    }
    if (m_inputCapture != nullptr) {
      m_inputCapture->suspend();
    }
    if (m_permissions->captureApprovalPending()) {
      m_permissions->dismissConfirmation();
    }

    m_sessionLock = std::make_unique<SessionLock>(*this, lock, m_lockedHint.get());
    updateDrmLeaseState();
    m_sessionLock->start();
  }

  void Server::activateSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }

    if (!m_sessionLocked) {
      if (m_greeter.active()) {
        m_greeter.activated();
      }
      m_lockFocusOutput.clear();
      if (View* focused = View::fromSurface(m_seat->wlr()->keyboard_state.focused_surface)) {
        if (Workspace* workspace = focused->workspace(); workspace != nullptr && workspace->group() != nullptr) {
          if (const Output* output = workspace->group()->output(); output != nullptr) {
            m_lockFocusOutput = output->wlr()->name;
          }
        }
      }

      m_permissions->dismissConfirmation();
      if (m_inputCapture != nullptr) {
        m_inputCapture->suspend();
      }
      if (m_globalShortcuts != nullptr) {
        m_globalShortcuts->suspend();
      }
      if (m_eisInput != nullptr) {
        m_eisInput->setSessionLocked(true);
      }
      m_sessionLocked = true;
      m_effects.setSuspended(true);
      m_effects.applyOutputEffects();
      m_overview->forceClose();
      m_overlays->hideForLock();
      m_cursor->resetMode();
      m_cursor->clearConstraint();
      m_focus.clearNormalFocus();
      updateIdleInhibit();
    }

    updateLockBlank();
    setLockBlankEnabled(true);
    m_sceneRoots->raiseLock();
  }

  void Server::unlockSession() {
    if (m_greeter.login()) {
      stop();
      return;
    }
    // The unlocking client still needs its sync reply. Detach before it disconnects.
    m_greeter.stop();
    m_sessionLocked = false;
    if (m_eisInput != nullptr) {
      m_eisInput->setSessionLocked(false);
    }
    m_effects.setSuspended(false);
    m_effects.applyOutputEffects();
    for (const auto& output : m_outputs) {
      if (output->effectEligible() > 0) {
        output->scheduleEffectFrame();
      }
    }
    updateIdleInhibit();
    setLockBlankEnabled(false);
    // The cursor need not sit on the output that had focus, so restore the
    // remembered one. refocus() then keeps that output's active workspace, which
    // is what makes unlocking on an empty workspace stay there.
    Output* output = m_lockFocusOutput.empty() ? nullptr : outputFromName(m_lockFocusOutput);
    m_lockFocusOutput.clear();
    m_focus.refocus(output);
    setLockState(LockState::Unlocked);
  }

  void Server::removeSessionLock(SessionLock* lock) {
    if (m_sessionLock.get() != lock) {
      return;
    }
    m_sessionLock.reset();
    m_greeter.lockDestroyed();
    updateDrmLeaseState();
    if (!m_sessionLocked) {
      m_sceneRoots->setEnabled(SceneRoot::Lock, false);
      if (!m_greeter.active()) {
        setLockState(LockState::Unlocked);
      }
    }
  }

  void Server::setLockBlankEnabled(bool enabled) {
    m_sceneRoots->setEnabled(SceneRoot::Lock, enabled);
    wlr_scene_node_set_enabled(&m_lockBlank->node, enabled);
    if (enabled) {
      m_sceneRoots->raiseLock();
    }
  }

  // Security boundary: never defer this through Dirty. One stale frame can
  // expose content that the lock exists to hide.
  void Server::updateLockBlank() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_outputLayout, nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    auto color = config().colors.backdrop;
    if (loginSession()) {
      color = handoffBackdrop(color);
    }
    color[3] = 1.0F;
    wlr_scene_rect_set_color(m_lockBlank, color.data());
    wlr_scene_rect_set_size(m_lockBlank, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_lockBlank->node, layoutBox.x, layoutBox.y);
  }

} // namespace umbriel
