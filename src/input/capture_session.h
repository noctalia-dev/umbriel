#pragma once

#include "input/capture_approvals.h"
#include "input/capture_devices.h"
#include "input/capture_sources.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct umbriel_input_capture_session_v1_interface;
struct wl_client;
struct wl_resource;
struct wlr_cursor;
struct wlr_input_device;
struct wlr_keyboard;

namespace umbriel {

  class CaptureSession;
  class Cursor;
  class Keyboards;
  class SessionState;

  // The one capture session that has the input now, if any.
  class CaptureFloor {
  public:
    // Runs when a session took the input or gave it back, with what that session captures. Local delivery must have
    // ended when it returns.
    using Changed = std::function<void(bool active, uint32_t capabilities)>;

    void setChanged(Changed changed) { m_changed = std::move(changed); }
    CaptureSession* holder() const { return m_holder; }
    uint32_t capabilities() const;
    // Returns the number that names this activation on both transports.
    uint32_t take(CaptureSession& session);
    void giveBack();

  private:
    Changed m_changed;
    CaptureSession* m_holder = nullptr;
    uint32_t m_lastActivation = 0;
  };

  // One client's umbriel_input_capture_session: what it may capture, the barriers that start it, and whether it is
  // armed.
  class CaptureSession {
  public:
    // What every session shares.
    struct Shared {
      const SessionState& state;
      const CaptureSources& sources;
      const Keyboards& keyboards;
      Cursor& cursor;
      CaptureApprovals& approvals;
      CaptureFloor& floor;
    };

    // `destroyed` runs when the resource goes away and must destroy the session.
    CaptureSession(
        const Shared& shared, wl_resource* resource, uint64_t id, std::function<void(CaptureSession&)> destroyed
    );
    ~CaptureSession();

    CaptureSession(const CaptureSession&) = delete;
    CaptureSession& operator=(const CaptureSession&) = delete;

    uint64_t id() const { return m_id; }
    wl_resource* resource() const { return m_resource; }
    uint32_t capabilities() const { return m_request.capabilities; }
    uint64_t peer() const { return m_peer; }
    const std::string& grantId() const { return m_grantId; }
    CaptureDevices& devices() { return m_devices; }
    // The barriers that may start a capture now; empty while the session is not armed.
    const std::vector<InputCaptureBarrier>& armedBarriers() const;

    // The user answered.
    void answer(bool allowed, bool remember);
    // The permission ended, or the client broke the protocol.
    void close();
    // Compositor escape, locking, and session deactivation: disarms the session and drops an unanswered request.
    void suspend();
    // The desktop changed, which voids the barriers.
    void zonesChanged(uint32_t previousZoneSet);

    void activate(uint32_t barrier, double x, double y);
    void sendMotion(double dx, double dy);
    // Turns the positions an absolute device reports into relative motion.
    void sendAbsoluteMotion(const wlr_input_device* device, double x, double y);
    void noteAbsolutePosition(const wlr_input_device* device, double x, double y);
    void forgetAbsoluteDevice(const wlr_input_device* device) { m_absoluteTargets.erase(device); }
    void removeKeyboard(const wlr_keyboard* keyboard);
    void updateKeymap(wlr_keyboard* keyboard);

  private:
    enum class Stage : uint8_t {
      // Not started yet.
      New,
      // The user is being asked.
      Pending,
      Refused,
      Approved,
      Closed,
    };

    static CaptureSession& from(wl_resource* resource);
    static const struct umbriel_input_capture_session_v1_interface kInterface;

    bool usable() const;
    void result(uint32_t request, bool success) const;
    void start(uint32_t request, const char* label, uint32_t capabilities);
    void approve(const InputCaptureGrant& grant);
    void refuse(uint32_t reason);
    void sendZones(uint32_t request);
    void addBarrier(const InputCaptureBarrier& barrier);
    void clearBarriers();
    void commitBarriers(uint32_t request, uint32_t zoneSet);
    void connect(uint32_t request);
    void enable(uint32_t request);
    void release(uint32_t activation, const std::pair<double, double>* position);
    void setPersistence(uint32_t mode, const char* token, const char* instance);

    // Compositor-initiated suspension signals Deactivated before Disabled. Client-requested Disable and Release emit no
    // unsolicited lifecycle signal.
    void deactivate(bool signal);
    void disable(bool signal);

    Shared m_shared;
    wl_resource* m_resource;
    uint64_t m_id;
    std::function<void(CaptureSession&)> m_destroyed;
    CaptureDevices m_devices;
    Stage m_stage = Stage::New;
    CaptureRequest m_request;
    std::string m_restoreToken;
    std::string m_grantId;
    uint64_t m_peer = 0;
    uint32_t m_startRequest = 0;
    // The zones the client saw last. It can only place barriers on those.
    uint32_t m_seenZoneSet = 0;
    uint32_t m_activation = 0;
    bool m_enabled = false;
    bool m_tooManyBarriers = false;
    std::vector<InputCaptureBarrier> m_barriers;
    std::vector<InputCaptureBarrier> m_pendingBarriers;
    std::unordered_map<const wlr_input_device*, std::pair<double, double>> m_absoluteTargets;
  };

} // namespace umbriel
