#include "input/capture_session.h"

#include "core/log.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "umbriel-input-capture-v1-server-protocol.h"
#include "wlr.h"

#include <algorithm>
#include <limits>
#include <string_view>
#include <unistd.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("input-capture");
    constexpr size_t kMaxBarriers = 256;
    constexpr size_t kMaxAbsoluteDevices = 64;
    constexpr size_t kMaxNameLength = 256;
    constexpr size_t kMaxTokenLength = 4096;
    constexpr size_t kTokenLength = 64;
    constexpr uint32_t kSuccess = 0;
    constexpr uint32_t kCancelled = 1;
    constexpr uint32_t kFailure = 2;

    wl_fixed_t protocolPosition(double value) {
      constexpr double minimum = static_cast<double>(std::numeric_limits<int32_t>::min()) / 256.0;
      constexpr double maximum = static_cast<double>(std::numeric_limits<int32_t>::max()) / 256.0;
      return wl_fixed_from_double(std::clamp(value, minimum, maximum));
    }
  } // namespace

  uint32_t CaptureFloor::capabilities() const { return m_holder != nullptr ? m_holder->capabilities() : 0; }

  uint32_t CaptureFloor::take(CaptureSession& session) {
    m_holder = &session;
    // 0 names no activation.
    if (++m_lastActivation == 0) {
      ++m_lastActivation;
    }
    const uint32_t activation = m_lastActivation;
    m_changed(true, session.capabilities());
    return activation;
  }

  void CaptureFloor::giveBack() {
    const uint32_t capabilities = this->capabilities();
    m_holder = nullptr;
    m_changed(false, capabilities);
  }

  CaptureSession::CaptureSession(
      const Shared& shared, wl_resource* resource, uint64_t id, std::function<void(CaptureSession&)> destroyed
  )
      : m_shared(shared), m_resource(resource), m_id(id), m_destroyed(std::move(destroyed)),
        m_devices(
            wl_display_get_event_loop(wl_client_get_display(wl_resource_get_client(resource))), shared.sources,
            shared.keyboards, {.interrupted = [this] { disable(true); }, .lost = [this] { close(); }}
        ) {
    m_request.client = wl_resource_get_client(resource);
    wl_resource_set_implementation(resource, &kInterface, this, [](wl_resource* destroyed) {
      CaptureSession& self = from(destroyed);
      self.m_destroyed(self);
    });
  }

  CaptureSession::~CaptureSession() {
    deactivate(false);
    if (m_stage == Stage::Pending) {
      m_shared.approvals.withdraw(m_id);
    }
  }

  CaptureSession& CaptureSession::from(wl_resource* resource) {
    return *static_cast<CaptureSession*>(wl_resource_get_user_data(resource));
  }

  bool CaptureSession::usable() const { return m_stage == Stage::Approved && m_shared.state.interactive(); }

  const std::vector<InputCaptureBarrier>& CaptureSession::armedBarriers() const {
    static const std::vector<InputCaptureBarrier> kNone;
    return m_enabled && usable() && m_devices.ready() ? m_barriers : kNone;
  }

  void CaptureSession::result(uint32_t request, bool success) const {
    umbriel_input_capture_session_v1_send_result(m_resource, request, success ? kSuccess : kFailure);
  }

  void CaptureSession::setPersistence(uint32_t mode, const char* token, const char* instance) {
    if (m_stage != Stage::New || mode > 2 || token == nullptr || instance == nullptr) {
      close();
      return;
    }
    const std::string_view tokenText(token);
    const std::string_view instanceText(instance);
    if (tokenText.size() > kMaxTokenLength || instanceText.size() > kMaxNameLength) {
      close();
      return;
    }
    m_request.persistMode = mode;
    m_request.applicationInstance = instanceText;
    m_restoreToken = tokenText.size() == kTokenLength ? tokenText : std::string_view{};
  }

  void CaptureSession::start(uint32_t request, const char* label, uint32_t capabilities) {
    if (m_stage != Stage::New
        || !m_shared.state.interactive()
        || label == nullptr
        || std::string_view(label).size() > kMaxNameLength
        || (capabilities & (kCaptureKeyboard | kCapturePointer)) == 0) {
      umbriel_input_capture_session_v1_send_started(m_resource, request, kFailure, 0);
      return;
    }
    m_startRequest = request;
    m_request.capabilities = capabilities & (kCaptureKeyboard | kCapturePointer);
    m_request.application = label;
    m_peer = m_shared.approvals.peer(m_request.client);
    if (!m_restoreToken.empty()) {
      const auto approval = m_shared.approvals.restore(m_request, std::exchange(m_restoreToken, {}));
      if (approval) {
        m_peer = approval->peer;
        approve(approval->grant);
        return;
      }
    }
    m_stage = Stage::Pending;
    m_shared.approvals.ask(m_id, m_request);
  }

  void CaptureSession::approve(const InputCaptureGrant& grant) {
    m_stage = Stage::Approved;
    m_grantId = grant.id;
    if (grant.persistMode != 0 && wl_resource_get_version(m_resource) >= 2) {
      umbriel_input_capture_session_v1_send_grant(m_resource, m_startRequest, grant.persistMode, grant.token.c_str());
    }
    umbriel_input_capture_session_v1_send_started(m_resource, m_startRequest, kSuccess, m_request.capabilities);
  }

  void CaptureSession::refuse(uint32_t reason) {
    m_stage = Stage::Refused;
    umbriel_input_capture_session_v1_send_started(m_resource, m_startRequest, reason, 0);
  }

  void CaptureSession::answer(bool allowed, bool remember) {
    if (m_stage != Stage::Pending) {
      return;
    }
    if (!allowed || !m_shared.state.interactive()) {
      refuse(kCancelled);
      return;
    }
    if (!remember) {
      approve({});
      return;
    }
    if (m_request.persistMode != 0) {
      if (const auto approval = m_shared.approvals.remember(m_request)) {
        m_peer = approval->peer;
        approve(approval->grant);
        return;
      }
      kLog.error("unable to save input capture permission; capture was not started");
    }
    refuse(kFailure);
  }

  void CaptureSession::close() {
    if (m_stage == Stage::Closed) {
      return;
    }
    disable(true);
    if (m_stage == Stage::Pending) {
      m_shared.approvals.withdraw(m_id);
      refuse(kFailure);
    }
    m_stage = Stage::Closed;
    m_devices.close();
    umbriel_input_capture_session_v1_send_closed(m_resource);
  }

  void CaptureSession::suspend() {
    disable(true);
    if (m_stage == Stage::Pending) {
      m_shared.approvals.withdraw(m_id);
      refuse(kCancelled);
    }
  }

  void CaptureSession::sendZones(uint32_t request) {
    const bool allowed = usable();
    if (allowed) {
      for (const InputCaptureZone& zone : m_shared.sources.zones) {
        umbriel_input_capture_session_v1_send_zone(m_resource, request, zone.width, zone.height, zone.x, zone.y);
      }
      m_seenZoneSet = m_shared.sources.zoneSet;
    }
    umbriel_input_capture_session_v1_send_zones_done(
        m_resource, request, allowed ? kSuccess : kFailure, m_shared.sources.zoneSet
    );
  }

  void CaptureSession::zonesChanged(uint32_t previousZoneSet) {
    disable(true);
    m_barriers.clear();
    m_devices.replacePointer();
    if (m_stage == Stage::Approved) {
      umbriel_input_capture_session_v1_send_zones_changed(m_resource, previousZoneSet);
    }
  }

  void CaptureSession::addBarrier(const InputCaptureBarrier& barrier) {
    if (m_pendingBarriers.size() >= kMaxBarriers) {
      m_tooManyBarriers = true;
      return;
    }
    m_pendingBarriers.push_back(barrier);
  }

  void CaptureSession::clearBarriers() {
    disable(true);
    m_barriers.clear();
    m_pendingBarriers.clear();
    m_tooManyBarriers = false;
  }

  void CaptureSession::commitBarriers(uint32_t request, uint32_t zoneSet) {
    disable(true);
    m_barriers.clear();
    const bool current =
        usable() && !m_tooManyBarriers && zoneSet == m_shared.sources.zoneSet && zoneSet == m_seenZoneSet;
    for (const InputCaptureBarrier& barrier : m_pendingBarriers) {
      const bool duplicate = std::ranges::count(m_pendingBarriers, barrier.id, &InputCaptureBarrier::id) != 1;
      if (!current || duplicate || !validInputCaptureBarrier(m_shared.sources.zones, barrier)) {
        umbriel_input_capture_session_v1_send_barrier_failed(m_resource, request, barrier.id);
      } else {
        m_barriers.push_back(barrier);
      }
    }
    m_pendingBarriers.clear();
    m_tooManyBarriers = false;
    umbriel_input_capture_session_v1_send_barriers_done(m_resource, request, current ? kSuccess : kFailure);
  }

  void CaptureSession::connect(uint32_t request) {
    const int fd = usable() ? m_devices.connect(m_request.capabilities) : -1;
    if (fd >= 0) {
      umbriel_input_capture_session_v1_send_eis_fd(m_resource, request, fd);
      ::close(fd);
    }
    result(request, fd >= 0);
  }

  void CaptureSession::enable(uint32_t request) {
    const bool allowed = usable() && m_devices.connected();
    if (allowed) {
      m_enabled = true;
    }
    result(request, allowed);
  }

  void CaptureSession::release(uint32_t activation, const std::pair<double, double>* position) {
    if (m_shared.floor.holder() != this || m_activation != activation) {
      return;
    }
    if (position != nullptr) {
      const auto [x, y] = *position;
      const bool contained = std::ranges::any_of(m_shared.sources.zones, [x, y](const InputCaptureZone& zone) {
        return x >= zone.x
            && y >= zone.y
            && x < static_cast<double>(zone.x) + zone.width
            && y < static_cast<double>(zone.y) + zone.height;
      });
      if (contained) {
        wlr_cursor_warp_closest(m_shared.cursor.wlr(), nullptr, x, y);
      }
    }
    deactivate(false);
  }

  void CaptureSession::activate(uint32_t barrier, double x, double y) {
    // Local delivery ends before any held key is sent to EI. The activation number is identical on both transports.
    m_activation = m_shared.floor.take(*this);
    umbriel_input_capture_session_v1_send_activated(
        m_resource, m_activation, protocolPosition(x), protocolPosition(y), barrier
    );
    m_devices.begin(m_activation);
  }

  void CaptureSession::deactivate(bool signal) {
    if (m_shared.floor.holder() != this) {
      return;
    }
    m_devices.end();
    m_absoluteTargets.clear();
    m_shared.floor.giveBack();
    if (signal) {
      umbriel_input_capture_session_v1_send_deactivated(m_resource, m_activation);
    }
  }

  void CaptureSession::disable(bool signal) {
    deactivate(signal);
    if (std::exchange(m_enabled, false) && signal) {
      umbriel_input_capture_session_v1_send_disabled(m_resource);
    }
  }

  void CaptureSession::sendMotion(double dx, double dy) {
    m_absoluteTargets.clear();
    m_devices.sendMotion(dx, dy);
  }

  void CaptureSession::sendAbsoluteMotion(const wlr_input_device* device, double x, double y) {
    // The first sample after switching devices establishes its baseline. Subtracting the frozen local cursor would
    // repeat all prior movement.
    if (const auto previous = m_absoluteTargets.find(device); previous != m_absoluteTargets.end()) {
      m_devices.sendMotion(x - previous->second.first, y - previous->second.second);
    } else if (m_absoluteTargets.size() >= kMaxAbsoluteDevices) {
      m_absoluteTargets.erase(m_absoluteTargets.begin());
    }
    noteAbsolutePosition(device, x, y);
  }

  void CaptureSession::noteAbsolutePosition(const wlr_input_device* device, double x, double y) {
    m_absoluteTargets[device] = {x, y};
  }

  void CaptureSession::removeKeyboard(const wlr_keyboard* keyboard) {
    if (m_devices.hasKeyboard(keyboard)) {
      disable(true);
      m_devices.removeKeyboard(keyboard);
    }
  }

  void CaptureSession::updateKeymap(wlr_keyboard* keyboard) {
    if (!m_devices.hasCurrentKeymap(keyboard)) {
      removeKeyboard(keyboard);
      m_devices.addKeyboard(keyboard);
    }
  }

  const struct umbriel_input_capture_session_v1_interface CaptureSession::kInterface{
      .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
      .start = [](wl_client*, wl_resource* resource, uint32_t request, const char* label,
                  uint32_t capabilities) { from(resource).start(request, label, capabilities); },
      .get_zones = [](wl_client*, wl_resource* resource, uint32_t request) { from(resource).sendZones(request); },
      .clear_barriers = [](wl_client*, wl_resource* resource) { from(resource).clearBarriers(); },
      .add_barrier = [](wl_client*, wl_resource* resource, uint32_t id, int32_t x1, int32_t y1, int32_t x2,
                        int32_t y2) { from(resource).addBarrier({.id = id, .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2}); },
      .commit_barriers = [](wl_client*, wl_resource* resource, uint32_t request,
                            uint32_t zoneSet) { from(resource).commitBarriers(request, zoneSet); },
      .connect_eis = [](wl_client*, wl_resource* resource, uint32_t request) { from(resource).connect(request); },
      .enable = [](wl_client*, wl_resource* resource, uint32_t request) { from(resource).enable(request); },
      .disable =
          [](wl_client*, wl_resource* resource, uint32_t request) {
            CaptureSession& self = from(resource);
            self.disable(false);
            self.result(request, self.m_stage == Stage::Approved);
          },
      .release =
          [](wl_client*, wl_resource* resource, uint32_t request, uint32_t activation, uint32_t hasPosition,
             wl_fixed_t x, wl_fixed_t y) {
            CaptureSession& self = from(resource);
            const std::pair position{wl_fixed_to_double(x), wl_fixed_to_double(y)};
            self.release(activation, hasPosition != 0 ? &position : nullptr);
            self.result(request, self.m_stage == Stage::Approved);
          },
      .set_persistence = [](wl_client*, wl_resource* resource, uint32_t mode, const char* token,
                            const char* instance) { from(resource).setPersistence(mode, token, instance); },
  };

} // namespace umbriel
