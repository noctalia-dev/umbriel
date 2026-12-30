#include "server/lock_controller.h"

#include "config/store.h"
#include "core/log.h"
#include "core/process.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "lock/locked_hint.h"
#include "lock/session_lock.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/ipc.h"
#include "server/overlays.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <memory>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  LockController::LockController(Server& server) : m_server(server) {}

  LockController::~LockController() = default;

  void LockController::connect(wlr_session_lock_manager_v1* manager) {
    m_blank = wlr_scene_rect_create(m_server.sceneRoots().tree(SceneRoot::Lock), 0, 0, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_blank, 0);
    wlr_scene_node_set_enabled(&m_blank->node, false);
    m_newLock.notify = onNewLock;
    wl_signal_add(&manager->events.new_lock, &m_newLock);
  }

  void LockController::disconnect() { wl_list_remove(&m_newLock.link); }

  void LockController::createHint(wl_event_loop* loop) { m_hint = std::make_unique<LockedHint>(loop); }

  void LockController::clear() {
    m_session.reset();
    m_hint.reset();
  }

  bool LockController::startLogin(const char* executable) {
    return m_greeter.start(m_server.display(), executable, GreeterProcess::Mode::Login, [this] { m_server.stop(); });
  }

  const char* LockController::hintOwner() const {
    if (m_hint == nullptr) {
      return "none";
    }
    return m_hint->active() ? "umbriel" : "desktop";
  }

  void LockController::setState(State state) {
    if (m_state == state) {
      return;
    }
    if (state == State::Pending) {
      ++m_cycle;
    }
    m_state = state;
    m_server.stateEvents().changed(StateEvent::SessionLock);
  }

  bool LockController::request(std::string* error) {
    if (m_state != State::Unlocked) {
      return true;
    }
    if (m_server.sessionState().stopping()
        || !m_greeter.start(
            m_server.display(), resolveExecutable("pollen-greeter"), GreeterProcess::Mode::Lock, [this] {
              kLog.error("greeter exited before securing the session");
              setState(State::Unlocked);
            }
        )) {
      if (error != nullptr) {
        *error = "session lock unavailable";
      }
      kLog.error("cannot launch pollen-greeter");
      return false;
    }
    setState(State::Pending);
    return true;
  }

  void LockController::onNewLock(wl_listener* listener, void* data) {
    LockController* self;
    self = wl_container_of(listener, self, m_newLock);
    self->begin(static_cast<wlr_session_lock_v1*>(data));
  }

  void LockController::begin(wlr_session_lock_v1* lock) {
    if (m_server.sessionState().stopping()
        || m_session != nullptr
        || !m_greeter.accept(wl_resource_get_client(lock->resource))) {
      kLog.info("denying session lock; one is already active");
      wlr_session_lock_v1_destroy(lock);
      return;
    }

    if (m_state == State::Unlocked) {
      setState(State::Pending);
    }
    m_server.screenshots().cancel();
    m_server.permissions().failGlobalShortcuts();
    if (m_server.globalShortcuts() != nullptr) {
      m_server.globalShortcuts()->suspend();
    }
    if (m_server.inputCapture() != nullptr) {
      m_server.inputCapture()->suspend();
    }
    if (m_server.permissions().captureApprovalPending()) {
      m_server.permissions().dismissConfirmation();
    }

    m_session = std::make_unique<SessionLock>(m_server, lock, m_hint.get());
    m_server.sessionState().setLocking(true);
    m_server.updateDrmLeaseState();
    m_session->start();
  }

  void LockController::activate(SessionLock* lock) {
    if (m_session.get() != lock) {
      return;
    }

    if (!m_server.sessionState().hidden()) {
      if (m_greeter.active()) {
        m_greeter.activated();
      }
      m_focusOutput.clear();
      if (View* focused = View::fromSurface(m_server.seatFocus().surface())) {
        if (Workspace* workspace = focused->workspace(); workspace != nullptr && workspace->group() != nullptr) {
          if (const DesktopOutput* output = workspace->group()->output(); output != nullptr) {
            m_focusOutput = output->wlr()->name;
          }
        }
      }

      m_server.permissions().dismissConfirmation();
      if (m_server.inputCapture() != nullptr) {
        m_server.inputCapture()->suspend();
      }
      if (m_server.globalShortcuts() != nullptr) {
        m_server.globalShortcuts()->suspend();
      }
      if (m_server.eisInput() != nullptr) {
        m_server.eisInput()->setSessionLocked(true);
      }
      m_server.sessionState().hide();
      m_server.effects().setSuspended(true);
      m_server.effects().applyOutputEffects();
      // While the window under the pointer can still hear that its swipe ended.
      m_server.gestures()->cancelActive();
      m_server.overview()->forceClose();
      m_server.overlays().hideForLock();
      m_server.cursor()->grab().reset();
      m_server.cursor()->constraints().clear();
      m_server.focus().clearNormalFocus();
      m_server.updateIdleInhibit();
    }

    updateBlank();
    setBlankEnabled(true);
    m_server.sceneRoots().raiseLock();
  }

  void LockController::unlock() {
    if (m_greeter.login()) {
      m_server.stop();
      return;
    }
    // The unlocking client still needs its sync reply. Detach before it disconnects.
    m_greeter.stop();
    m_server.sessionState().reveal();
    if (m_server.eisInput() != nullptr) {
      m_server.eisInput()->setSessionLocked(false);
    }
    m_server.effects().setSuspended(false);
    m_server.effects().applyOutputEffects();
    for (const auto& output : m_server.outputs().all()) {
      if (output->effectEligible() > 0) {
        output->scheduleEffectFrame();
      }
    }
    m_server.updateIdleInhibit();
    setBlankEnabled(false);
    // The cursor need not sit on the output that had focus, so restore the
    // remembered one. refocus() then keeps that output's active workspace, which
    // is what makes unlocking on an empty workspace stay there.
    DesktopOutput* output = m_focusOutput.empty() ? nullptr : m_server.desktopOutputs().named(m_focusOutput);
    m_focusOutput.clear();
    m_server.focus().refocus(output);
    setState(State::Unlocked);
  }

  void LockController::remove(SessionLock* lock) {
    if (m_session.get() != lock) {
      return;
    }
    m_session.reset();
    m_greeter.lockDestroyed();
    m_server.sessionState().setLocking(false);
    m_server.updateDrmLeaseState();
    if (!m_server.sessionState().hidden()) {
      m_server.sceneRoots().setEnabled(SceneRoot::Lock, false);
      if (!m_greeter.active()) {
        setState(State::Unlocked);
      }
    }
  }

  void LockController::setBlankEnabled(bool enabled) {
    m_server.sceneRoots().setEnabled(SceneRoot::Lock, enabled);
    wlr_scene_node_set_enabled(&m_blank->node, enabled);
    if (enabled) {
      m_server.sceneRoots().raiseLock();
    }
  }

  // Security boundary: never defer this through Dirty. One stale frame can
  // expose content that the lock exists to hide.
  void LockController::updateBlank() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_server.desktopOutputs().layout(), nullptr, &layoutBox);
    if (layoutBox.width <= 0 || layoutBox.height <= 0) {
      return;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect_set_color(m_blank, color.data());
    wlr_scene_rect_set_size(m_blank, layoutBox.width, layoutBox.height);
    wlr_scene_node_set_position(&m_blank->node, layoutBox.x, layoutBox.y);
  }

} // namespace umbriel
