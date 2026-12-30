#pragma once

#include "server/screenshot_request.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

struct wl_client;
struct wl_display;
struct wl_resource;
struct wlr_box;
struct wlr_security_context_v1_state;

namespace umbriel {
  struct ScreenshotImageSize;
  struct ScreenshotPointer;

  // The capture requests of clients, and the shell that handles the compositor's own screenshot actions. One request at
  // a time holds the connection between the two.
  class ScreenshotProtocol {
  public:
    struct Hooks {
      std::function<bool(const wl_client*)> admits;
      // Whether the capture started. Its result comes back through the reply functions below.
      std::function<bool(const ScreenshotRequest&)> capture;
      // The client went away before its reply.
      std::function<void()> abandoned;
    };

    ScreenshotProtocol(wl_display* display, Hooks hooks);

    ScreenshotProtocol(const ScreenshotProtocol&) = delete;
    ScreenshotProtocol& operator=(const ScreenshotProtocol&) = delete;

    // Only unrestricted clients of the session's own user may capture. `context` is null for an unrestricted client.
    static bool admits(const wl_client* client, const wlr_security_context_v1_state* context);

    // A shell delivers the compositor's own screenshot actions.
    bool handlesActions() const { return m_target != nullptr; }
    // The capture an action asks of the shell. Empty after reporting why it cannot start.
    std::optional<ScreenshotRequest>
    handlerRequest(ScreenshotTarget target, const ScreenshotArg& arg, std::string* error) const;
    // Tells the shell that the capture it is to deliver has started.
    void handlerStarted(ScreenshotTarget target, const ScreenshotArg& arg, bool locked);

    // Report why a capture cannot start, to the caller or the log. Always false.
    static bool reject(std::string* error, std::string_view reason);

    // Replies to the current request. All but region() end it.
    void region(const wlr_box& box) const;
    void
    image(int fd, std::span<const ScreenshotImageSize> images, const ScreenshotPointer& cursor, SelectionAction action);
    void color(uint32_t rgb);
    void cancelled();
    void failed();

  private:
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    // Fails an empty request.
    static void request(wl_resource* resource, uint32_t serial, const std::optional<ScreenshotRequest>& request);
    static void disconnect(wl_resource* resource);
    static void bindHandler(wl_client* client, void* data, uint32_t version, uint32_t id);
    void releaseRequester();

    Hooks m_hooks;
    wl_resource* m_requester = nullptr;
    uint32_t m_serial = 0;
    wl_resource* m_handler = nullptr;
    // The handler's capture manager, once it has set its options.
    wl_resource* m_target = nullptr;
    // The freeze, confirm and region options the handler set.
    ScreenshotRequest m_handlerOptions;
    bool m_handlerRemembers = true;
    uint32_t m_handlerSerial = 0;
    bool m_handlerRequest = false;
  };
} // namespace umbriel
