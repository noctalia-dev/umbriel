#include "server/lock_controller.h"

#include "config/store.h"
#include "core/log.h"
#include "core/process.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "lock/locked_hint.h"
#include "lock/session_lock.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "server/permissions.h"
#include "server/screenshot.h"
#include "server/session_isolation.h"
#include "wlr.h"

#include <memory>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  } // namespace

  LockController::LockController(
      SceneContext scene, SessionContext session, SessionIsolation& isolation, Permissions& permissions,
      Screenshots& screenshots, Hooks hooks
  )
      : m_scene(scene), m_sessionContext(session), m_isolation(isolation), m_permissions(permissions),
        m_screenshots(screenshots), m_hooks(std::move(hooks)) {}

  LockController::~LockController() = default;

  void LockController::connect(wl_display* display) {
    m_display = display;
    m_blank = wlr_scene_rect_create(m_scene.roots.tree(SceneRoot::Lock), 0, 0, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_blank, 0);
    wlr_scene_node_set_enabled(&m_blank->node, false);
    m_newLock.notify = onNewLock;
    wl_signal_add(&wlr_session_lock_manager_v1_create(display)->events.new_lock, &m_newLock);
  }

  void LockController::disconnect() { wl_list_remove(&m_newLock.link); }

  void LockController::createHint(wl_event_loop* loop) { m_hint = std::make_unique<LockedHint>(loop); }

  void LockController::clear() {
    m_session.reset();
    m_hint.reset();
  }

  bool LockController::startLogin(const char* executable) {
    return m_greeter.start(m_display, executable, GreeterProcess::Mode::Login, [this] { m_hooks.endCompositor(); });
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
    m_sessionContext.events.changed(StateEvent::SessionLock);
  }

  bool LockController::request(std::string* error) {
    if (m_state != State::Unlocked) {
      return true;
    }
    if (m_sessionContext.state.stopping()
        || !m_greeter.start(m_display, resolveExecutable("pollen-greeter"), GreeterProcess::Mode::Lock, [this] {
             kLog.error("greeter exited before securing the session");
             setState(State::Unlocked);
           })) {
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
    if (m_sessionContext.state.stopping()
        || m_session != nullptr
        || !m_greeter.accept(wl_resource_get_client(lock->resource))) {
      kLog.info("denying session lock; one is already active");
      wlr_session_lock_v1_destroy(lock);
      return;
    }

    if (m_state == State::Unlocked) {
      setState(State::Pending);
    }
    m_screenshots.cancel();
    m_permissions.suspendInputSharing();

    m_session = std::make_unique<SessionLock>(
        lock, wl_display_get_event_loop(m_display), m_hint.get(), m_scene, m_sessionContext,
        SessionLock::Hooks{
            .presenting = [this] { activate(); },
            .locked = [this] { setState(State::Locked); },
            .unlocked = [this] { unlock(); },
            .destroyed = [this] { release(); },
            .visibilityChanged = [this] { m_hooks.visibilityChanged(); },
        }
    );
    m_hooks.lockHeld(true);
    m_session->start();
  }

  void LockController::activate() {
    // A new client can take over a session whose previous one crashed while it was locked.
    if (!m_sessionContext.state.hidden()) {
      if (m_greeter.active()) {
        m_greeter.activated();
      }
      m_permissions.setSessionHidden(true);
      m_isolation.hideForLock();
    }

    updateBlank();
    setBlankEnabled(true);
  }

  void LockController::unlock() {
    if (m_greeter.login()) {
      m_hooks.endCompositor();
      return;
    }
    // The unlocking client still needs its sync reply. Detach before it disconnects.
    m_greeter.stop();
    m_isolation.reveal();
    m_permissions.setSessionHidden(false);
    setBlankEnabled(false);
    m_isolation.returnFocus();
    setState(State::Unlocked);
  }

  void LockController::release() {
    m_session.reset();
    m_greeter.lockDestroyed();
    m_hooks.lockHeld(false);
    if (!m_sessionContext.state.hidden()) {
      m_scene.roots.setEnabled(SceneRoot::Lock, false);
      if (!m_greeter.active()) {
        setState(State::Unlocked);
      }
    }
  }

  void LockController::setBlankEnabled(bool enabled) {
    m_scene.roots.setEnabled(SceneRoot::Lock, enabled);
    wlr_scene_node_set_enabled(&m_blank->node, enabled);
    if (enabled) {
      m_scene.roots.raiseLock();
    }
  }

  // Security boundary: never defer this through Dirty. One stale frame can
  // expose content that the lock exists to hide.
  void LockController::updateBlank() {
    wlr_box layoutBox{};
    wlr_output_layout_get_box(m_scene.outputs.layout(), nullptr, &layoutBox);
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
