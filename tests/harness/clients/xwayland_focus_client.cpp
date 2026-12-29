// Maps a managed X11 window and reports both forms of X focus. Commands on
// stdin use `state LABEL`; each produces one line after a server round trip.
// REQUEST_FULLSCREEN sends a fullscreen request on MapNotify. APP_ID overrides the WM_CLASS application name.

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <poll.h>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>
#include <xcb/xcb.h>

namespace {
  struct Atoms {
    xcb_atom_t utf8String = XCB_ATOM_NONE;
    xcb_atom_t netWmName = XCB_ATOM_NONE;
    xcb_atom_t netActiveWindow = XCB_ATOM_NONE;
    xcb_atom_t netWmState = XCB_ATOM_NONE;
    xcb_atom_t netWmStateFullscreen = XCB_ATOM_NONE;
    xcb_atom_t netWmStateDemandsAttention = XCB_ATOM_NONE;
    xcb_atom_t wmProtocols = XCB_ATOM_NONE;
    xcb_atom_t wmDeleteWindow = XCB_ATOM_NONE;
    xcb_atom_t netWmPing = XCB_ATOM_NONE;
    xcb_atom_t netWmWindowType = XCB_ATOM_NONE;
    xcb_atom_t netWmWindowTypeUtility = XCB_ATOM_NONE;
  };

  struct State {
    xcb_connection_t* connection = nullptr;
    xcb_screen_t* screen = nullptr;
    Atoms atoms;
    std::array<xcb_window_t, 1> windows{};
    std::array<std::string, 1> names;
    std::string commands;
    bool running = true;
    std::string inputModel = "passive";
  };

  xcb_atom_t internAtom(xcb_connection_t* connection, std::string_view name) {
    const xcb_intern_atom_cookie_t cookie =
        xcb_intern_atom(connection, false, static_cast<uint16_t>(name.size()), name.data());
    xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(connection, cookie, nullptr);
    if (reply == nullptr) {
      return XCB_ATOM_NONE;
    }
    const xcb_atom_t atom = reply->atom;
    std::free(reply);
    return atom;
  }

  bool loadAtoms(State& state) {
    state.atoms.utf8String = internAtom(state.connection, "UTF8_STRING");
    state.atoms.netWmName = internAtom(state.connection, "_NET_WM_NAME");
    state.atoms.netActiveWindow = internAtom(state.connection, "_NET_ACTIVE_WINDOW");
    state.atoms.netWmState = internAtom(state.connection, "_NET_WM_STATE");
    state.atoms.netWmStateFullscreen = internAtom(state.connection, "_NET_WM_STATE_FULLSCREEN");
    state.atoms.netWmStateDemandsAttention = internAtom(state.connection, "_NET_WM_STATE_DEMANDS_ATTENTION");
    state.atoms.wmProtocols = internAtom(state.connection, "WM_PROTOCOLS");
    state.atoms.wmDeleteWindow = internAtom(state.connection, "WM_DELETE_WINDOW");
    state.atoms.netWmPing = internAtom(state.connection, "_NET_WM_PING");
    state.atoms.netWmWindowType = internAtom(state.connection, "_NET_WM_WINDOW_TYPE");
    state.atoms.netWmWindowTypeUtility = internAtom(state.connection, "_NET_WM_WINDOW_TYPE_UTILITY");
    return state.atoms.utf8String != XCB_ATOM_NONE
        && state.atoms.netWmName != XCB_ATOM_NONE
        && state.atoms.netActiveWindow != XCB_ATOM_NONE
        && state.atoms.netWmState != XCB_ATOM_NONE
        && state.atoms.netWmStateFullscreen != XCB_ATOM_NONE
        && state.atoms.netWmStateDemandsAttention != XCB_ATOM_NONE
        && state.atoms.wmProtocols != XCB_ATOM_NONE
        && state.atoms.wmDeleteWindow != XCB_ATOM_NONE
        && state.atoms.netWmPing != XCB_ATOM_NONE
        && state.atoms.netWmWindowType != XCB_ATOM_NONE
        && state.atoms.netWmWindowTypeUtility != XCB_ATOM_NONE;
  }

  void requestNetWmState(State& state, xcb_atom_t atom, bool enable) {
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = state.windows[0];
    event.type = state.atoms.netWmState;
    event.data.data32[0] = enable ? 1 : 0;
    event.data.data32[1] = atom;
    event.data.data32[3] = 1;
    xcb_send_event(
        state.connection, false, state.screen->root,
        XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, reinterpret_cast<const char*>(&event)
    );
    xcb_flush(state.connection);
  }

  void requestFullscreen(State& state, bool fullscreen) {
    requestNetWmState(state, state.atoms.netWmStateFullscreen, fullscreen);
    std::println("fullscreen-requested={}", fullscreen);
  }

  bool hasNetWmState(const State& state, xcb_atom_t atom) {
    const auto cookie =
        xcb_get_property(state.connection, false, state.windows[0], state.atoms.netWmState, XCB_ATOM_ATOM, 0, 32);
    auto* reply = xcb_get_property_reply(state.connection, cookie, nullptr);
    bool found = false;
    if (reply != nullptr && reply->type == XCB_ATOM_ATOM && reply->format == 32) {
      const auto* atoms = static_cast<const xcb_atom_t*>(xcb_get_property_value(reply));
      const auto count = xcb_get_property_value_length(reply) / static_cast<int>(sizeof(xcb_atom_t));
      for (int index = 0; index < count; ++index) {
        found |= atoms[index] == atom;
      }
    }
    std::free(reply);
    return found;
  }

  std::string windowName(const State& state, xcb_window_t window) {
    if (window == XCB_NONE) {
      return "none";
    }
    if (window == XCB_INPUT_FOCUS_POINTER_ROOT) {
      return "pointer-root";
    }
    for (size_t index = 0; index < state.windows.size(); ++index) {
      if (window == state.windows[index]) {
        return state.names[index];
      }
    }
    return std::format("other:0x{:x}", window);
  }

  std::optional<xcb_window_t> activeWindow(const State& state) {
    const xcb_get_property_cookie_t cookie = xcb_get_property(
        state.connection, false, state.screen->root, state.atoms.netActiveWindow, XCB_ATOM_WINDOW, 0, 1
    );
    xcb_get_property_reply_t* reply = xcb_get_property_reply(state.connection, cookie, nullptr);
    if (reply == nullptr) {
      return std::nullopt;
    }
    std::optional<xcb_window_t> window;
    if (reply->type == XCB_ATOM_WINDOW
        && reply->format == 32
        && xcb_get_property_value_length(reply) >= static_cast<int>(sizeof(xcb_window_t))) {
      xcb_window_t value = XCB_NONE;
      std::memcpy(&value, xcb_get_property_value(reply), sizeof(value));
      window = value;
    }
    std::free(reply);
    return window;
  }

  void reportState(const State& state, std::string_view label) {
    const xcb_get_input_focus_cookie_t cookie = xcb_get_input_focus(state.connection);
    xcb_get_input_focus_reply_t* reply = xcb_get_input_focus_reply(state.connection, cookie, nullptr);
    const xcb_window_t input = reply != nullptr ? reply->focus : XCB_NONE;
    std::free(reply);
    const std::optional<xcb_window_t> active = activeWindow(state);
    std::println(
        "state label={} input={} active={}", label, windowName(state, input),
        active.has_value() ? windowName(state, *active) : "missing"
    );
  }

  void setHints(State& state, bool input, bool urgent) {
    constexpr uint32_t inputHint = 1U << 0;
    constexpr uint32_t urgencyHint = 1U << 8;
    const std::array<uint32_t, 9> hints{inputHint | (urgent ? urgencyHint : 0U), input ? 1U : 0U, 0, 0, 0, 0, 0, 0, 0};
    xcb_change_property(
        state.connection, XCB_PROP_MODE_REPLACE, state.windows[0], XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 32,
        hints.size(), hints.data()
    );
  }

  void handleCommand(State& state, std::string_view command) {
    constexpr std::string_view prefix = "state ";
    if (command.starts_with(prefix) && command.size() > prefix.size()) {
      reportState(state, command.substr(prefix.size()));
    } else if (command == "fullscreen") {
      std::println("fullscreen={}", hasNetWmState(state, state.atoms.netWmStateFullscreen));
    } else if (command == "geometry") {
      // The window's root position and size as the X server holds them, which is what the client was configured to.
      const xcb_get_geometry_cookie_t geometryCookie = xcb_get_geometry(state.connection, state.windows[0]);
      const xcb_translate_coordinates_cookie_t rootCookie =
          xcb_translate_coordinates(state.connection, state.windows[0], state.screen->root, 0, 0);
      xcb_get_geometry_reply_t* geometry = xcb_get_geometry_reply(state.connection, geometryCookie, nullptr);
      xcb_translate_coordinates_reply_t* root = xcb_translate_coordinates_reply(state.connection, rootCookie, nullptr);
      if (geometry != nullptr && root != nullptr) {
        std::println("geometry={} {} {} {}", root->dst_x, root->dst_y, geometry->width, geometry->height);
      } else {
        std::println("geometry=unavailable");
      }
      std::free(geometry);
      std::free(root);
    } else if (command == "fullscreen true") {
      requestFullscreen(state, true);
    } else if (command == "fullscreen false") {
      requestFullscreen(state, false);
    } else if (command == "input true" || command == "input false") {
      setHints(state, command == "input true", false);
      xcb_flush(state.connection);
      std::println("input-requested={}", command == "input true");
    } else if (command == "attention") {
      std::println("attention={}", hasNetWmState(state, state.atoms.netWmStateDemandsAttention));
    } else if (command == "attention true" || command == "attention false") {
      requestNetWmState(state, state.atoms.netWmStateDemandsAttention, command == "attention true");
    } else if (command == "urgent true" || command == "urgent false") {
      setHints(state, state.inputModel == "passive", command == "urgent true");
      xcb_flush(state.connection);
    } else if (command == "unmap" || command == "map") {
      if (command == "unmap") {
        xcb_unmap_window(state.connection, state.windows[0]);
      } else {
        xcb_map_window(state.connection, state.windows[0]);
      }
      xcb_flush(state.connection);
      std::println("{}-requested", command);
    } else if (command.starts_with("decorations ")) {
      const xcb_atom_t motif = internAtom(state.connection, "_MOTIF_WM_HINTS");
      const uint32_t hints[]{2, 0, command == "decorations on" ? 1U : 0U, 0, 0};
      xcb_change_property(state.connection, XCB_PROP_MODE_REPLACE, state.windows[0], motif, motif, 32, 5, hints);
      xcb_flush(state.connection);
    } else if (command == "quit") {
      state.running = false;
    } else if (!command.empty()) {
      std::println(stderr, "xwayland-focus-client: unknown command '{}'", command);
      state.running = false;
    }
  }

  void readCommands(State& state) {
    std::array<char, 1024> buffer{};
    const ssize_t count = read(STDIN_FILENO, buffer.data(), buffer.size());
    if (count == 0) {
      state.running = false;
      return;
    }
    if (count < 0) {
      if (errno != EAGAIN && errno != EINTR) {
        std::println(stderr, "xwayland-focus-client: stdin read failed: {}", std::strerror(errno));
        state.running = false;
      }
      return;
    }
    state.commands.append(buffer.data(), static_cast<size_t>(count));
    size_t newline = std::string::npos;
    while ((newline = state.commands.find('\n')) != std::string::npos) {
      const std::string command = state.commands.substr(0, newline);
      state.commands.erase(0, newline + 1);
      handleCommand(state, command);
    }
  }

  void handleEvent(State& state, const xcb_generic_event_t& event) {
    const uint8_t type = event.response_type & static_cast<uint8_t>(~0x80U);
    if (type == XCB_MAP_NOTIFY && std::getenv("REQUEST_FULLSCREEN") != nullptr) {
      requestFullscreen(state, true);
      return;
    }
    if (type == XCB_PROPERTY_NOTIFY) {
      const auto& property = reinterpret_cast<const xcb_property_notify_event_t&>(event);
      if (property.atom == state.atoms.netWmState) {
        std::println("fullscreen-state-updated");
      }
      return;
    }
    if (type == XCB_FOCUS_IN || type == XCB_FOCUS_OUT) {
      const auto& focus = reinterpret_cast<const xcb_focus_in_event_t&>(event);
      std::println("focus {} window={}", type == XCB_FOCUS_IN ? "in" : "out", windowName(state, focus.event));
      return;
    }
    if (type == XCB_KEY_PRESS || type == XCB_KEY_RELEASE) {
      const auto& key = reinterpret_cast<const xcb_key_press_event_t&>(event);
      std::println(
          "key window={} code={} state={}", windowName(state, key.event), key.detail,
          type == XCB_KEY_PRESS ? "pressed" : "released"
      );
      return;
    }
    if (type == XCB_BUTTON_PRESS || type == XCB_BUTTON_RELEASE) {
      const auto& button = reinterpret_cast<const xcb_button_press_event_t&>(event);
      std::println(
          "button window={} code={} state={}", windowName(state, button.event), button.detail,
          type == XCB_BUTTON_PRESS ? "pressed" : "released"
      );
      return;
    }
    if (type == XCB_CLIENT_MESSAGE) {
      const auto& message = reinterpret_cast<const xcb_client_message_event_t&>(event);
      if (message.type == state.atoms.wmProtocols && message.data.data32[0] == state.atoms.wmDeleteWindow) {
        state.running = false;
      }
    }
  }

  bool createWindow(State& state, size_t index, int16_t x) {
    const xcb_window_t window = xcb_generate_id(state.connection);
    state.windows[index] = window;
    constexpr uint32_t eventMask = XCB_EVENT_MASK_STRUCTURE_NOTIFY
        | XCB_EVENT_MASK_PROPERTY_CHANGE
        | XCB_EVENT_MASK_FOCUS_CHANGE
        | XCB_EVENT_MASK_KEY_PRESS
        | XCB_EVENT_MASK_KEY_RELEASE
        | XCB_EVENT_MASK_BUTTON_PRESS
        | XCB_EVENT_MASK_BUTTON_RELEASE;
    const xcb_atom_t frameExtents = std::getenv("GTK_FRAME_EXTENTS") != nullptr
        ? internAtom(state.connection, "_GTK_FRAME_EXTENTS")
        : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
    const uint32_t values[] = {
        frameExtents != XCB_ATOM_NONE ? state.screen->white_pixel : state.screen->black_pixel, eventMask
    };
    xcb_create_window(
        state.connection, XCB_COPY_FROM_PARENT, window, state.screen->root, x, 80, 480, 360, 0,
        XCB_WINDOW_CLASS_INPUT_OUTPUT, state.screen->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values
    );

    const std::string& name = state.names[index];
    xcb_change_property(
        state.connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8,
        static_cast<uint32_t>(name.size()), name.data()
    );
    xcb_change_property(
        state.connection, XCB_PROP_MODE_REPLACE, window, state.atoms.netWmName, state.atoms.utf8String, 8,
        static_cast<uint32_t>(name.size()), name.data()
    );
    const char* appId = std::getenv("APP_ID");
    const std::string wmClass = name + '\0' + (appId != nullptr ? appId : "UmbrielXwaylandFocus") + '\0';
    xcb_change_property(
        state.connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8,
        static_cast<uint32_t>(wmClass.size()), wmClass.data()
    );
    setHints(state, state.inputModel == "passive", false);
    const std::array<xcb_atom_t, 2> protocols{state.atoms.wmDeleteWindow, state.atoms.netWmPing};
    xcb_change_property(
        state.connection, XCB_PROP_MODE_REPLACE, window, state.atoms.wmProtocols, XCB_ATOM_ATOM, 32,
        state.inputModel == "none" ? 2 : 1, protocols.data()
    );
    if (state.inputModel == "none") {
      xcb_change_property(
          state.connection, XCB_PROP_MODE_REPLACE, window, state.atoms.netWmWindowType, XCB_ATOM_ATOM, 32, 1,
          &state.atoms.netWmWindowTypeUtility
      );
    }
    if (frameExtents != XCB_ATOM_NONE) {
      const std::array<uint32_t, 4> margins{32, 32, 32, 32};
      xcb_change_property(
          state.connection, XCB_PROP_MODE_REPLACE, window, frameExtents, XCB_ATOM_CARDINAL, 32, margins.size(),
          margins.data()
      );
    }
    xcb_map_window(state.connection, window);
    return xcb_connection_has_error(state.connection) == 0;
  }
} // namespace

int main(int argc, char** argv) {
  if (argc < 2 || argc > 3) {
    std::println(stderr, "usage: xwayland-focus-client TITLE [passive|none]");
    return 2;
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);

  int screenNumber = 0;
  State state;
  if (argc == 3) {
    state.inputModel = argv[2];
    if (state.inputModel != "passive" && state.inputModel != "none") {
      std::println(stderr, "xwayland-focus-client: unknown input model '{}'", state.inputModel);
      return 2;
    }
  }
  state.connection = xcb_connect(nullptr, &screenNumber);
  state.names = {argv[1]};
  if (state.connection == nullptr || xcb_connection_has_error(state.connection) != 0) {
    std::println(stderr, "xwayland-focus-client: failed to connect to DISPLAY");
    return 1;
  }

  const xcb_setup_t* setup = xcb_get_setup(state.connection);
  xcb_screen_iterator_t screens = xcb_setup_roots_iterator(setup);
  for (int index = 0; index < screenNumber && screens.rem != 0; ++index) {
    xcb_screen_next(&screens);
  }
  state.screen = screens.data;
  if (state.screen == nullptr || !loadAtoms(state) || !createWindow(state, 0, 80)) {
    std::println(stderr, "xwayland-focus-client: failed to create windows");
    xcb_disconnect(state.connection);
    return 1;
  }
  xcb_flush(state.connection);
  std::println("ready window=0x{:x}", state.windows[0]);

  const int xcbFd = xcb_get_file_descriptor(state.connection);
  while (state.running && xcb_connection_has_error(state.connection) == 0) {
    const std::array<pollfd, 2> descriptors{{
        {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
        {.fd = xcbFd, .events = POLLIN, .revents = 0},
    }};
    auto ready = descriptors;
    const int result = poll(ready.data(), ready.size(), -1);
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      std::println(stderr, "xwayland-focus-client: poll failed: {}", std::strerror(errno));
      break;
    }
    if ((ready[0].revents & (POLLIN | POLLHUP)) != 0) {
      readCommands(state);
    }
    if ((ready[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
      while (xcb_generic_event_t* event = xcb_poll_for_event(state.connection)) {
        handleEvent(state, *event);
        std::free(event);
      }
    }
  }

  for (xcb_window_t window : state.windows) {
    xcb_destroy_window(state.connection, window);
  }
  xcb_disconnect(state.connection);
  return state.running ? 1 : 0;
}
