#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <sys/types.h>

struct wl_event_loop;
struct wlr_input_device;
struct wlr_keyboard_modifiers;

namespace umbriel {

  class Cursor;
  class DesktopOutputs;
  class Keyboards;
  class PointerDevices;
  class SessionState;
  class XwaylandOutputs;

  // Lets X11 clients type and point through Xwayland's input emulation, once the user allows it.
  class EisInput {
  public:
    struct Hooks {
      // Whether a process may speak to the emulation socket.
      std::function<bool(pid_t)> authenticate;
      std::function<void(uint64_t, std::string_view)> authorize;
      std::function<void(uint64_t)> authorizationCancelled;
      // A prompt is on screen, which no emulated input may answer.
      std::function<bool()> promptVisible;
      // Where X11 places each output.
      std::function<const XwaylandOutputs&()> outputs;
    };

    EisInput(
        const SessionState& state, const DesktopOutputs& outputs, const Cursor& cursor, Keyboards& keyboards,
        PointerDevices& pointers
    );
    ~EisInput();
    EisInput(const EisInput&) = delete;
    EisInput& operator=(const EisInput&) = delete;

    // Opens the emulation socket and returns it, or -1.
    [[nodiscard]] int start(wl_event_loop* loop, Hooks hooks);
    void stop();
    bool running() const { return m_impl != nullptr; }

    static bool ownsDevice(const wlr_input_device* device);
    void authorizeClient(uint64_t id, bool allowed);
    void applyConfig();
    void updateOutputs();
    void updateModifiers(const wlr_keyboard_modifiers& modifiers);
    void setSessionLocked(bool locked);

  private:
    struct Impl;

    const SessionState& m_state;
    const DesktopOutputs& m_outputs;
    const Cursor& m_cursor;
    Keyboards& m_keyboards;
    PointerDevices& m_pointers;
    std::unique_ptr<Impl> m_impl;
  };

} // namespace umbriel
