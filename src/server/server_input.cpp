#include "config/config.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "input/key_router.h"
#include "input/keyboard.h"
#include "input/keyboards.h"
#include "input/pointer_devices.h"
#include "input/pointer_warp_protocol.h"
#include "input/seat.h"
#include "input/shortcuts_inhibitors.h"
#include "input/switches.h"
#include "input/tablet_devices.h"
#include "input/text_input.h"
#include "input/touch_devices.h"
#include "scene/overlays.h"
#include "scene/screenshot_selection.h"
#include "server/action_dispatcher.h"
#include "server/server.h"
#include "view/activation.h"
#include "view/view.h"
#include "view/window_protocols.h"
#include "wlr.h"
#if UMBRIEL_HAS_XWAYLAND
#include "xwayland/xwayland.h"
#endif

#include <stdexcept>

namespace umbriel {

  // The units refer to each other, so each may only store the references it is given until all of them exist. The seat
  // comes first: the others create their protocols on its display.
  void Server::createInput(const Desktop& desktop) {
    const SessionContext session = sessionContext();
    const SceneContext scene = sceneContext();
    const InputTargets targets{
        .outputs = m_desktopOutputs,
        .desktop = desktop,
        .hitTest = *m_hitTest,
        .focus = *m_focus,
        .hold = m_pointerHold,
    };
    const InputPath path{
        .activity = m_inputActivity.ref(),
        .capture = m_inputCapture.ref(),
        .selection = m_screenshotSelection.ref(),
        .bindings = m_bindings.ref(),
        .shortcuts = m_globalShortcuts.ref(),
        .seat = m_seat.ref(),
    };

    m_inputActivity.emplace(m_idleInhibitors->notifier(), m_seatFocus, [this] { m_outputs->wake(); });
    m_inputCapture.emplace(m_sessionState, m_desktopOutputs, m_keyboards.ref(), m_cursor.ref());
    m_globalShortcuts.emplace(m_sessionState, *m_inputCapture, m_bindings.ref());
    m_shortcutsInhibitors.emplace(session);
    if (!m_shortcutsInhibitors->connect(m_display)) {
      throw std::runtime_error("failed to create keyboard-shortcuts-inhibit manager");
    }
    m_bindings.emplace(
        session, m_overview.ref(), m_pointerHold, *m_shortcutsInhibitors, m_keyboards.ref(),
        Bindings::Hooks{
            .run = [this](const Keybind& bind, std::string* error) { return m_actions->run(bind, error); },
            .confirmsPrompt = [this](KeybindAction action) { return m_permissions->confirmsVisibleDialog(action); },
        }
    );

    m_seat.emplace(m_display, m_sessionState, *m_focus, m_cursor.ref(), *m_inputCapture, *m_sceneRoots);
    m_seatFocus.attach(
        m_seat->wlr(),
        {
            .enter = [this](wlr_surface* surface, SeatFocus::Grab grab) { m_keyboards->enterFocus(surface, grab); },
            .clear = [this] { m_keyboards->clearFocus(); },
        }
    );
    m_inputMethodRelay.emplace(m_seat->wlr(), m_desktopOutputs, *m_sceneRoots, m_keyboards.ref());

    m_cursor.emplace(session, scene, targets, path, m_gestures.ref(), cursorHooks());
    m_desktopOutputs.setPointer(m_cursor->wlr());
    createScreenshots();
    m_outputs->watchLayout();
    m_gestures.emplace(*m_cursor, session, targets, path);
    m_pointerWarpProtocol = std::make_unique<PointerWarpProtocol>(m_display, *m_cursor);

#if UMBRIEL_HAS_XWAYLAND
    m_eisInput.emplace(m_sessionState, m_desktopOutputs, *m_cursor, m_keyboards.ref(), m_pointers.ref());
#endif
    m_keyRouter.emplace(session, path, m_keyboards.ref(), *m_cursor, m_overview.ref(), keyRouterHooks());
    m_keyboards.emplace(
        session, path, *m_inputMethodRelay,
#if UMBRIEL_HAS_XWAYLAND
        *m_eisInput,
#endif
        *m_keyRouter,
        Keyboards::Hooks{
#if UMBRIEL_HAS_XWAYLAND
            .leftXwayland =
                [this] {
                  if (m_xwayland != nullptr) {
                    m_xwayland->scheduleFocusClear();
                  }
                },
#endif
            .countChanged = [this] { updateSeatCapabilities(); },
        }
    );
    m_pointers.emplace(m_display, *m_cursor, *m_bindings, *m_inputCapture);
    m_touchDevices.emplace(m_cursor->wlr(), [this] { updateSeatCapabilities(); });
    m_tabletDevices.emplace(*m_cursor, m_seatFocus, *m_inputActivity);
    m_switches.emplace(
        wl_display_get_event_loop(m_display), m_sessionState, [this](const std::string& command, const char* setting) {
          m_launcher->spawn({.command = command.c_str(), .description = setting});
        }
    );
    updateSeatCapabilities();
  }

  Cursor::Hooks Server::cursorHooks() {
    return {
        .modalVisible = [this] { return m_overlays->modalVisible(); },
        .approvalPending = [this] { return m_permissions->approvalPending(); },
        .popupGrabbed = [this] { return m_windowProtocols->popupGrabs(m_seat->wlr()); },
        .buttons =
            {
                .dismissOverlays = [this](
                                       double lx, double ly, bool screenshotShortcut
                                   ) { return m_overlays->dismissForPress(lx, ly, screenshotShortcut); },
                .hideCheatsheet = [this] { return m_overlays->hideCheatsheet(); },
            },
#if UMBRIEL_HAS_XWAYLAND
        .surfaceScale =
            [this](wlr_surface* surface) { return m_xwayland != nullptr ? m_xwayland->surfaceScale(surface) : 1.0; },
        .fromXwayland =
            [this](const wlr_surface* surface) { return m_xwayland != nullptr && m_xwayland->ownsSurface(surface); },
        .themeChanged =
            [this](wlr_xcursor_manager* theme) {
              if (m_xwayland != nullptr) {
                m_xwayland->applyCursor(theme);
              }
            },
#else
        .surfaceScale = [](wlr_surface*) { return 1.0; },
        .fromXwayland = [](const wlr_surface*) { return false; },
        .themeChanged = {},
#endif
    };
  }

  KeyRouter::Hooks Server::keyRouterHooks() {
    return {
        .answerPrompt =
            [this](const KeyRouter::Press& press) {
              return m_permissions->handleKeyPress(
                  press.keysyms, press.rawKeysym, press.modifiers, press.modifierOnly, press.fresh,
                  press.keyboard.virtualDevice()
              );
            },
        .swallowsKeyRepeat = [this] { return m_permissions->swallowsKeyRepeat(); },
        .blocksVirtualKeyboard = [this] { return m_permissions->blocksVirtualKeyboard(); },
        .cheatsheetVisible = [this] { return m_overlays->cheatsheetVisible(); },
        .hideCheatsheet = [this] { m_overlays->hideCheatsheet(); },
        .switchVt =
            [this](unsigned vt) {
              if (m_session == nullptr) {
                return false;
              }
              m_globalShortcuts->suspend();
              m_inputCapture->suspend();
              if (!wlr_session_change_vt(m_session, vt)) {
                wlr_log(WLR_ERROR, "failed to switch to VT %u", vt);
              }
              return true;
            },
    };
  }

  void Server::startInputSharing() {
    m_inputCapture->start(
        m_display,
        {
            .ask = [this](
                       uint64_t id, std::string_view name, uint32_t persistMode
                   ) { m_permissions->requestInputCapture(id, name, persistMode); },
            .withdraw = [this](uint64_t id) { m_permissions->cancelInputCapture(id); },
        },
        [this](bool active, uint32_t capabilities) { inputCaptureChanged(active, capabilities); }
    );
    m_globalShortcuts->start(
        m_display,
        {
            .authorize = [this](
                             auto id, auto application, const auto& bind
                         ) { m_permissions->requestGlobalShortcuts(id, application, bind); },
            .authorizationCancelled = [this](auto id) { m_permissions->cancelGlobalShortcuts(id); },
            .promptVisible = [this] { return m_overlays->confirmationVisible(); },
        }
    );
    m_keyboards->reportHeldKeys();
  }

  void Server::inputCaptureChanged(bool active, uint32_t capabilities) {
    if (m_sessionState.stopping()) {
      return;
    }
    if (active) {
      m_permissions->suspendGlobalShortcuts();
    }
    const bool keyboard = (capabilities & kCaptureKeyboard) != 0;
    const bool pointer = (capabilities & kCapturePointer) != 0;
    m_bindings->pendingReleases().clearForCapture(keyboard, pointer);
    if (keyboard) {
      m_keyboards->setCaptured(active);
      if (!active && !m_sessionState.hidden()) {
        m_focus->refocus();
#if UMBRIEL_HAS_XWAYLAND
        if (const wlr_keyboard* current = wlr_seat_get_keyboard(m_seat->wlr()); current != nullptr) {
          m_eisInput->updateModifiers(current->modifiers);
        }
#endif
      }
    }
    if (pointer) {
      m_cursor->setInputCaptured(active);
    }
  }

  void Server::updateSeatCapabilities() {
    if (m_keyboards.alive() && m_touchDevices.alive()) {
      m_seat->updateCapabilities(!m_keyboards->empty(), !m_touchDevices->empty());
    }
  }

  void Server::addInputDevice(wlr_input_device* device) {
    switch (device->type) {
    case WLR_INPUT_DEVICE_KEYBOARD:
      m_keyboards->add(device);
      break;
    case WLR_INPUT_DEVICE_POINTER:
      m_pointers->add(device);
      break;
    case WLR_INPUT_DEVICE_TOUCH:
      m_touchDevices->add(device);
      break;
    case WLR_INPUT_DEVICE_TABLET:
      m_tabletDevices->addTablet(device);
      break;
    case WLR_INPUT_DEVICE_TABLET_PAD:
      m_tabletDevices->addPad(device);
      break;
    case WLR_INPUT_DEVICE_SWITCH:
      m_switches->add(device);
      break;
    default:
      break;
    }
    updateSeatCapabilities();
  }

  // The backend destroys physical input devices after the seat and cursor, so their watchers go first.
  void Server::destroyInput() {
#if UMBRIEL_HAS_XWAYLAND
    m_eisInput->stop();
#endif
    m_keyboards.reset();
    m_shortcutsInhibitors->clearManual();
    m_pointers.reset();
    m_touchDevices.reset();
    m_tabletDevices.reset();
    m_switches.reset();
  }

} // namespace umbriel
