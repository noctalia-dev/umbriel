#pragma once

#include "server/screenshot_encoder.h"
#include "server/screenshot_protocol.h"
#include "server/screenshot_request.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct wl_client;
struct wl_display;
struct wlr_renderer;
struct wlr_scene_tree;
struct wlr_session;

namespace umbriel {
  class Cursor;
  class DesktopOutput;
  class DesktopOutputs;
  class SessionLock;
  class SessionState;
  struct Keybind;
  struct ScreenshotImageSize;

  // What may be captured now: nothing, only the lock screen, or the desktop.
  enum class ScreenshotScope : uint8_t { None, LockScreen, Desktop };
  // `lock` is the client holding or taking the lock, if any, and `session` null on a nested or headless backend.
  ScreenshotScope screenshotScope(const SessionState& state, const SessionLock* lock, const wlr_session* session);

  // Takes screenshots for actions and clients, from the request to the delivered image.
  // One encode and one selection or queued frame keep clipboard delivery ordered and bound GPU memory.
  class Screenshots {
  public:
    struct Hooks {
      std::function<ScreenshotScope()> scope;
      // The renderer changes when the GPU resets, which cancels every capture first.
      std::function<wlr_renderer*()> renderer;
      std::function<View*()> focusedWindow;
      // Starts a command with the image as its standard input.
      std::function<void(const std::string& command, int image)> pipe;
      // Takes ownership of the image.
      std::function<void(int image)> copy;
      // Whether a client may ask for captures.
      std::function<bool(const wl_client*)> admits;
    };

    Screenshots(
        wl_display* display, ScreenshotSelection& selection, const DesktopOutputs& outputs, const Cursor& cursor,
        wlr_scene_tree* lockRoot, Hooks hooks
    );
    ~Screenshots();

    Screenshots(const Screenshots&) = delete;
    Screenshots& operator=(const Screenshots&) = delete;

    // Run a screenshot action. A shell that handles them receives the capture unless the action pipes it.
    bool take(const Keybind& bind, std::string* error);
    // Ends the selection and drops the images still being encoded.
    void cancel();

  private:
    struct Pending;
    struct Delivery {
      ScreenshotDestination destination;
      ScreenshotScope scope = ScreenshotScope::None;
      SelectionAction action = SelectionAction::Default;
      std::vector<ScreenshotImageSize> images;
    };

    bool capture(const ScreenshotRequest& request, std::string* error);
    // Null after reporting why.
    std::unique_ptr<Pending> render(const ScreenshotRequest& request, ScreenshotScope scope, std::string* error);
    bool select(
        const ScreenshotRequest& request, std::unique_ptr<Pending> pending, const wlr_box& bounds, bool waitForRelease,
        std::string* error
    );
    void finishSelection(const ScreenshotSelection::Outcome& outcome);
    // Renders and composes what the user chose.
    bool complete(Pending& pending, const ScreenshotSelection::Outcome& outcome);
    void freezePointer(Pending& pending);
    bool submit(std::unique_ptr<Pending> pending);
    bool encode(Pending& pending);
    void deliver(EncodedScreenshot& image);
    // The client that asked is gone.
    void abandonRequest();

    ScreenshotSelection& m_selection;
    const DesktopOutputs& m_outputs;
    const Cursor& m_cursor;
    wlr_scene_tree* m_lockRoot;
    Hooks m_hooks;
    ScreenshotEncoder m_encoder;
    ScreenshotProtocol m_protocol;
    // The capture behind the selection.
    std::unique_ptr<Pending> m_selecting;
    std::unique_ptr<Pending> m_queued;
    // Of the image being encoded.
    Delivery m_delivery;
  };
} // namespace umbriel
