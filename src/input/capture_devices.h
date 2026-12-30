#pragma once

#include "input/capture_sources.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct eis;
struct eis_client;
struct eis_event;
struct eis_seat;
struct wl_event_loop;
struct wl_event_source;
struct wlr_keyboard;

namespace umbriel {

  class Keyboards;

  // What a capturing client receives through its EI connection: one keyboard for each physical one, and one pointer.
  // They carry input only between begin() and end().
  class CaptureDevices {
  public:
    struct Hooks {
      // A device the client relies on is about to change or go away.
      std::function<void()> interrupted;
      // The client left, or never spoke the right role.
      std::function<void()> lost;
    };

    CaptureDevices(wl_event_loop* loop, const CaptureSources& sources, const Keyboards& keyboards, Hooks hooks);
    ~CaptureDevices();

    CaptureDevices(const CaptureDevices&) = delete;
    CaptureDevices& operator=(const CaptureDevices&) = delete;

    // Opens the connection once and returns the client's end of it, or -1.
    [[nodiscard]] int connect(uint32_t capabilities);
    bool connected() const { return m_context != nullptr; }
    // Drops the client for good.
    void close();
    // The client bound everything that `capabilities` promised it.
    bool ready() const;

    void begin(uint32_t activation);
    // Lets go of everything the client still holds down.
    void end();

    void addKeyboard(wlr_keyboard* keyboard);
    // Whether the client has a device for this keyboard, and for its current keymap.
    bool hasKeyboard(const wlr_keyboard* keyboard) const;
    bool hasCurrentKeymap(const wlr_keyboard* keyboard) const;
    void removeKeyboard(const wlr_keyboard* keyboard);
    // Regions are immutable after device publication. Reannounces the pointer
    // so EI clients replace their desktop bounds when the outputs change.
    void replacePointer();

    void sendKey(const wlr_keyboard* keyboard, uint32_t keycode, bool pressed);
    void sendModifiers(const wlr_keyboard* keyboard);
    void sendMotion(double dx, double dy);
    void sendButton(uint32_t button, bool pressed);
    void sendAxis(uint32_t orientation, double delta, int32_t discrete);
    void sendFrame();

  private:
    struct KeyboardDevice;
    struct PointerDevice;

    void dispatch();
    void handleEvent(eis_event* event);
    void handleConnect(eis_client* candidate);
    void createPointer();
    KeyboardDevice* deviceFor(const wlr_keyboard* keyboard) const;
    void beginKeyboard(KeyboardDevice& keyboard);

    wl_event_loop* m_loop;
    const CaptureSources& m_sources;
    const Keyboards& m_keyboardState;
    Hooks m_hooks;
    uint32_t m_capabilities = 0;
    bool m_closed = false;
    bool m_keyboardBound = false;
    bool m_pointerBound = false;
    bool m_buttonsBound = false;
    bool m_scrollBound = false;
    eis* m_context = nullptr;
    eis_client* m_client = nullptr;
    eis_seat* m_seat = nullptr;
    wl_event_source* m_eventSource = nullptr;
    std::vector<std::unique_ptr<KeyboardDevice>> m_keyboards;
    std::unique_ptr<PointerDevice> m_pointer;
    // Set while input is redirected here.
    std::optional<uint32_t> m_activation;
  };

} // namespace umbriel
