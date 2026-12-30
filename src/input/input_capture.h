#pragma once

#include "input/capture_approvals.h"
#include "input/capture_session.h"
#include "input/capture_sources.h"

#include <cstdint>
#include <memory>
#include <string_view>
#include <unordered_set>
#include <vector>

struct umbriel_input_capture_manager_v1_interface;
struct wl_client;
struct wl_display;
struct wl_global;
struct wl_resource;
struct wlr_input_device;
struct wlr_keyboard;

namespace umbriel {

  class Cursor;
  class DesktopOutputs;
  class Keyboards;
  class SessionState;

  // The compositor owns capture permission and event routing. The private
  // Wayland bridge exposes only permission-scoped sessions and an EI FD.
  class InputCapture {
  public:
    InputCapture(const SessionState& state, const DesktopOutputs& outputs, const Keyboards& keyboards, Cursor& cursor);
    ~InputCapture();

    InputCapture(const InputCapture&) = delete;
    InputCapture& operator=(const InputCapture&) = delete;

    // Announces the protocol. Without this no client can capture anything.
    void start(wl_display* display, CaptureApprovals::Hooks approvals, CaptureFloor::Changed changed);
    // Ends every session and withdraws the protocol.
    void stop();

    void authorizeSession(uint64_t id, bool allowed, bool remember = false);
    std::vector<InputCapturePermission> permissions() { return m_approvals.permissions(); }
    [[nodiscard]] bool revokePermission(std::string_view id);

    bool active() const { return m_floor.holder() != nullptr; }
    bool capturesKeyboard() const { return (m_floor.capabilities() & kCaptureKeyboard) != 0; }
    bool capturesPointer() const { return (m_floor.capabilities() & kCapturePointer) != 0; }

    // Only physical devices are captured: emulated and virtual ones stay with the local desktop.
    void addKeyboard(wlr_keyboard* keyboard);
    void removeKeyboard(wlr_keyboard* keyboard);
    void updateKeymap(wlr_keyboard* keyboard);
    void addPointer(const wlr_input_device* device) { m_pointers.insert(device); }
    // Ends a capture that has the pointer.
    void removePointer(const wlr_input_device* device);
    bool observesPointer(const wlr_input_device* device) const { return m_pointers.contains(device); }
    void updateOutputs();

    // Compositor escape, locking, and session deactivation stop capture and
    // disarm barriers. A client must explicitly enable its session again.
    void suspend();

    // True consumes the event before any local client or compositor binding.
    // canActivate prevents a barrier from taking an existing interactive grab.
    bool captureMotion(double x, double y, double dx, double dy, bool canActivate);
    bool captureAbsoluteMotion(
        double x, double y, double targetX, double targetY, bool canActivate, const wlr_input_device* device
    );
    bool captureKey(const wlr_keyboard* keyboard, uint32_t keycode, bool pressed);
    bool captureModifiers(const wlr_keyboard* keyboard);
    bool captureButton(uint32_t button, bool pressed);
    bool captureAxis(uint32_t orientation, double delta, int32_t discrete);
    bool captureFrame();

  private:
    static const struct umbriel_input_capture_manager_v1_interface kInterface;

    void createSession(wl_client* client, wl_resource* manager, uint32_t id);
    void expireScope(wl_client* client, std::string_view scope);
    // The session that takes this kind of input now. Ends every capture first when the desktop is out of reach.
    CaptureSession* receiver(uint32_t capability);

    const SessionState& m_state;
    const DesktopOutputs& m_outputs;
    const Keyboards& m_keyboardState;
    Cursor& m_cursor;
    CaptureSources m_sources;
    std::unordered_set<const wlr_input_device*> m_pointers;
    CaptureApprovals m_approvals;
    CaptureFloor m_floor;
    wl_global* m_global = nullptr;
    uint64_t m_lastSession = 0;
    std::vector<std::unique_ptr<CaptureSession>> m_sessions;
    std::vector<wl_resource*> m_managers;
  };

} // namespace umbriel
