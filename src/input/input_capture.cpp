#include "input/input_capture.h"

#include "core/ipc_commands.h"
#include "core/log.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "umbriel-input-capture-v1-server-protocol.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("input-capture");
    constexpr size_t kMaxSessions = 16;
    constexpr size_t kMaxScopeLength = 256;
  } // namespace

  InputCapture::InputCapture(
      const SessionState& state, const DesktopOutputs& outputs, const Keyboards& keyboards, Cursor& cursor
  )
      : m_state(state), m_outputs(outputs), m_keyboardState(keyboards), m_cursor(cursor) {}

  InputCapture::~InputCapture() { stop(); }

  void InputCapture::start(wl_display* display, CaptureApprovals::Hooks approvals, CaptureFloor::Changed changed) {
    m_approvals.start(std::move(approvals));
    m_floor.setChanged(std::move(changed));
    updateOutputs();
    m_global = wl_global_create(
        display, &umbriel_input_capture_manager_v1_interface, 2, this,
        [](wl_client* client, void* data, uint32_t version, uint32_t id) {
          auto* self = static_cast<InputCapture*>(data);
          wl_resource* resource =
              wl_resource_create(client, &umbriel_input_capture_manager_v1_interface, static_cast<int>(version), id);
          if (resource == nullptr) {
            wl_client_post_no_memory(client);
            return;
          }
          wl_resource_set_implementation(resource, &kInterface, self, [](wl_resource* manager) {
            std::erase(static_cast<InputCapture*>(wl_resource_get_user_data(manager))->m_managers, manager);
          });
          self->m_managers.push_back(resource);
        }
    );
    if (m_global == nullptr) {
      kLog.error("failed to create the input capture global");
    }
  }

  void InputCapture::stop() {
    if (m_global != nullptr) {
      wl_global_destroy(m_global);
      m_global = nullptr;
    }
    while (!m_sessions.empty()) {
      wl_resource_destroy(m_sessions.back()->resource());
    }
    while (!m_managers.empty()) {
      wl_resource_destroy(m_managers.back());
    }
    m_approvals.stop();
  }

  const struct umbriel_input_capture_manager_v1_interface InputCapture::kInterface{
      .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
      .create_session =
          [](wl_client* client, wl_resource* manager, uint32_t id) {
            static_cast<InputCapture*>(wl_resource_get_user_data(manager))->createSession(client, manager, id);
          },
      .expire_scope =
          [](wl_client* client, wl_resource* manager, const char* scope) {
            if (scope != nullptr) {
              static_cast<InputCapture*>(wl_resource_get_user_data(manager))->expireScope(client, scope);
            }
          },
  };

  void InputCapture::createSession(wl_client* client, wl_resource* manager, uint32_t id) {
    if (m_sessions.size() >= kMaxSessions) {
      wl_resource_post_error(manager, 0, "too many input capture sessions");
      return;
    }
    wl_resource* resource =
        wl_resource_create(client, &umbriel_input_capture_session_v1_interface, wl_resource_get_version(manager), id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    m_sessions.push_back(
        std::make_unique<CaptureSession>(
            CaptureSession::Shared{
                .state = m_state,
                .sources = m_sources,
                .keyboards = m_keyboardState,
                .cursor = m_cursor,
                .approvals = m_approvals,
                .floor = m_floor,
            },
            resource, ++m_lastSession, [this](const CaptureSession& session) {
              std::erase_if(m_sessions, [&session](const auto& item) { return item.get() == &session; });
            }
        )
    );
  }

  void InputCapture::expireScope(wl_client* client, std::string_view scope) {
    if (scope.size() > kMaxScopeLength) {
      return;
    }
    const uint64_t expired = m_approvals.expireScope(client, std::string(scope));
    if (expired == 0) {
      return;
    }
    for (const auto& session : m_sessions) {
      if (session->peer() == expired) {
        session->close();
      }
    }
  }

  void InputCapture::authorizeSession(uint64_t id, bool allowed, bool remember) {
    if (const auto found = std::ranges::find(m_sessions, id, &CaptureSession::id); found != m_sessions.end()) {
      (*found)->answer(allowed, remember);
    }
  }

  bool InputCapture::revokePermission(std::string_view id) {
    const bool forgotten = m_approvals.revoke(id);
    for (const auto& session : m_sessions) {
      if (!session->grantId().empty() && (id == kRevokeAllWord || session->grantId() == id)) {
        session->close();
      }
    }
    return forgotten;
  }

  void InputCapture::addKeyboard(wlr_keyboard* keyboard) {
    if (keyboard == nullptr || std::ranges::contains(m_sources.keyboards, keyboard)) {
      return;
    }
    m_sources.keyboards.push_back(keyboard);
    for (const auto& session : m_sessions) {
      session->devices().addKeyboard(keyboard);
    }
  }

  void InputCapture::removeKeyboard(wlr_keyboard* keyboard) {
    for (const auto& session : m_sessions) {
      session->removeKeyboard(keyboard);
    }
    std::erase(m_sources.keyboards, keyboard);
  }

  void InputCapture::updateKeymap(wlr_keyboard* keyboard) {
    if (!std::ranges::contains(m_sources.keyboards, keyboard)) {
      return;
    }
    for (const auto& session : m_sessions) {
      session->updateKeymap(keyboard);
    }
  }

  void InputCapture::removePointer(const wlr_input_device* device) {
    // Emulated pointers come and go without a say in a capture, which only takes physical ones.
    if (m_pointers.erase(device) == 0) {
      return;
    }
    for (const auto& session : m_sessions) {
      session->forgetAbsoluteDevice(device);
    }
    // The device can go with a button held, and its release will never come.
    if (capturesPointer()) {
      suspend();
    }
  }

  void InputCapture::updateOutputs() {
    std::vector<InputCaptureZone> zones;
    for (const DesktopOutput* output : m_outputs.all()) {
      if (!output->desktopEnabled() || !output->wlr()->enabled) {
        continue;
      }
      const wlr_box box = output->layoutBox();
      if (box.width > 0 && box.height > 0) {
        zones.push_back(
            {.x = box.x,
             .y = box.y,
             .width = static_cast<uint32_t>(box.width),
             .height = static_cast<uint32_t>(box.height),
             .physicalScale = output->wlr()->scale}
        );
      }
    }
    std::ranges::sort(zones, [](const auto& first, const auto& second) {
      return std::tie(first.x, first.y, first.width, first.height, first.physicalScale)
          < std::tie(second.x, second.y, second.width, second.height, second.physicalScale);
    });
    if (zones == m_sources.zones) {
      return;
    }
    const uint32_t previous = m_sources.zoneSet;
    if (++m_sources.zoneSet == 0) {
      ++m_sources.zoneSet;
    }
    m_sources.zones = std::move(zones);
    for (const auto& session : m_sessions) {
      session->zonesChanged(previous);
    }
  }

  void InputCapture::suspend() {
    for (const auto& session : m_sessions) {
      session->suspend();
    }
  }

  CaptureSession* InputCapture::receiver(uint32_t capability) {
    if (!m_state.interactive()) {
      suspend();
      return nullptr;
    }
    return (m_floor.capabilities() & capability) != 0 ? m_floor.holder() : nullptr;
  }

  bool InputCapture::captureMotion(double x, double y, double dx, double dy, bool canActivate) {
    if (!std::isfinite(x + dx) || !std::isfinite(y + dy)) {
      return false;
    }
    if (CaptureSession* session = receiver(kCapturePointer)) {
      session->sendMotion(dx, dy);
      return true;
    }
    if (active() || !canActivate) {
      return false;
    }
    CaptureSession* chosen = nullptr;
    std::optional<InputCaptureCrossing> crossing;
    for (const auto& session : m_sessions) {
      const auto candidate = inputCaptureCrossing(m_sources.zones, session->armedBarriers(), x, y, dx, dy);
      if (candidate && (!crossing || candidate->fraction < crossing->fraction)) {
        chosen = session.get();
        crossing = candidate;
      }
    }
    if (chosen == nullptr) {
      return false;
    }
    wlr_cursor_warp_closest(m_cursor.wlr(), nullptr, x + crossing->fraction * dx, y + crossing->fraction * dy);
    chosen->activate(crossing->id, x + dx, y + dy);
    // The activation position includes overshoot. Sending this triggering
    // delta as well would apply that movement twice at the remote edge.
    return (chosen->capabilities() & kCapturePointer) != 0;
  }

  bool InputCapture::captureAbsoluteMotion(
      double x, double y, double targetX, double targetY, bool canActivate, const wlr_input_device* device
  ) {
    if (!std::isfinite(targetX) || !std::isfinite(targetY)) {
      return false;
    }
    if (CaptureSession* session = receiver(kCapturePointer)) {
      session->sendAbsoluteMotion(device, targetX, targetY);
      return true;
    }
    if (!captureMotion(x, y, targetX - x, targetY - y, canActivate)) {
      return false;
    }
    if (CaptureSession* session = m_floor.holder()) {
      session->noteAbsolutePosition(device, targetX, targetY);
    }
    return true;
  }

  bool InputCapture::captureKey(const wlr_keyboard* keyboard, uint32_t keycode, bool pressed) {
    CaptureSession* session = receiver(kCaptureKeyboard);
    if (session != nullptr) {
      session->devices().sendKey(keyboard, keycode, pressed);
    }
    return session != nullptr;
  }

  bool InputCapture::captureModifiers(const wlr_keyboard* keyboard) {
    CaptureSession* session = receiver(kCaptureKeyboard);
    if (session != nullptr) {
      session->devices().sendModifiers(keyboard);
    }
    return session != nullptr;
  }

  bool InputCapture::captureButton(uint32_t button, bool pressed) {
    CaptureSession* session = receiver(kCapturePointer);
    if (session != nullptr) {
      session->devices().sendButton(button, pressed);
    }
    return session != nullptr;
  }

  bool InputCapture::captureAxis(uint32_t orientation, double delta, int32_t discrete) {
    CaptureSession* session = receiver(kCapturePointer);
    if (session != nullptr) {
      session->devices().sendAxis(orientation, delta, discrete);
    }
    return session != nullptr;
  }

  bool InputCapture::captureFrame() {
    CaptureSession* session = receiver(kCapturePointer);
    if (session != nullptr) {
      session->devices().sendFrame();
    }
    return session != nullptr;
  }

} // namespace umbriel
