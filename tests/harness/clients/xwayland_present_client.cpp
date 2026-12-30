// An X11 client that presents full-window pixmaps back to back through the Present extension, the way a vsynced GL or
// Vulkan swapchain does, and prints one "complete SERIAL MODE MSEC" line per PresentCompleteNotify. Xwayland completes
// such a present on the window surface's next frame callback, or after a fallback timer of up to a second when none
// arrives, so the completion rate shows whether the compositor keeps ticking a window no output draws. MODE is flip,
// copy, skip, or suboptimal. Usage: xwayland-present-client TITLE WIDTH HEIGHT. It prints "ready window=ID" once mapped
// and runs until stdin closes.
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>
#include <xcb/present.h>
#include <xcb/xcb.h>

namespace {

  constexpr std::size_t kPixmapCount = 3;

  const char* modeName(uint8_t mode) {
    switch (mode) {
    case XCB_PRESENT_COMPLETE_MODE_COPY:
      return "copy";
    case XCB_PRESENT_COMPLETE_MODE_FLIP:
      return "flip";
    case XCB_PRESENT_COMPLETE_MODE_SKIP:
      return "skip";
    case XCB_PRESENT_COMPLETE_MODE_SUBOPTIMAL_COPY:
      return "suboptimal";
    default:
      return "unknown";
    }
  }

  long long elapsedMs(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  }

} // namespace

int main(int argc, char** argv) {
  if (argc != 4) {
    std::println(stderr, "usage: xwayland-present-client TITLE WIDTH HEIGHT");
    return 2;
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  xcb_connection_t* connection = xcb_connect(nullptr, nullptr);
  if (connection == nullptr || xcb_connection_has_error(connection) != 0) {
    std::println(stderr, "xwayland-present-client: cannot connect to DISPLAY");
    return 1;
  }
  const xcb_query_extension_reply_t* present = xcb_get_extension_data(connection, &xcb_present_id);
  if (present == nullptr || present->present == 0) {
    std::println(stderr, "xwayland-present-client: the Present extension is missing");
    return 1;
  }

  xcb_screen_t* screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
  const auto width = static_cast<uint16_t>(std::stoi(argv[2]));
  const auto height = static_cast<uint16_t>(std::stoi(argv[3]));
  const xcb_window_t window = xcb_generate_id(connection);
  const std::array<uint32_t, 2> windowValues{0x000000, XCB_EVENT_MASK_STRUCTURE_NOTIFY};
  xcb_create_window(
      connection, XCB_COPY_FROM_PARENT, window, screen->root, 0, 0, width, height, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
      screen->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, windowValues.data()
  );
  const std::string_view title = argv[1];
  xcb_change_property(
      connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8,
      static_cast<uint32_t>(title.size()), title.data()
  );

  // Full-window pixmaps, recreated at every new window size, so Xwayland can flip them onto the window's surface.
  std::array<xcb_pixmap_t, kPixmapCount> pixmaps{};
  const xcb_gcontext_t gc = xcb_generate_id(connection);
  const uint32_t foreground = 0x40a040;
  xcb_create_gc(connection, gc, screen->root, XCB_GC_FOREGROUND, &foreground);
  uint16_t pixmapWidth = 0;
  uint16_t pixmapHeight = 0;
  const auto createPixmaps = [&](uint16_t newWidth, uint16_t newHeight) {
    if (newWidth == pixmapWidth && newHeight == pixmapHeight) {
      return;
    }
    for (xcb_pixmap_t& pixmap : pixmaps) {
      if (pixmap != XCB_NONE) {
        xcb_free_pixmap(connection, pixmap);
      }
      pixmap = xcb_generate_id(connection);
      xcb_create_pixmap(connection, screen->root_depth, pixmap, window, newWidth, newHeight);
      const xcb_rectangle_t all{.x = 0, .y = 0, .width = newWidth, .height = newHeight};
      xcb_poly_fill_rectangle(connection, pixmap, gc, 1, &all);
    }
    pixmapWidth = newWidth;
    pixmapHeight = newHeight;
  };
  createPixmaps(width, height);

  const uint32_t eventId = xcb_generate_id(connection);
  xcb_present_select_input(connection, eventId, window, XCB_PRESENT_EVENT_MASK_COMPLETE_NOTIFY);
  xcb_map_window(connection, window);
  xcb_flush(connection);

  const auto start = std::chrono::steady_clock::now();
  uint32_t serial = 0;
  bool mapped = false;
  const auto presentNext = [&] {
    ++serial;
    // target_msc 0 without the async option asks for the next frame, as a vsynced swapchain does.
    xcb_present_pixmap(
        connection, window, pixmaps[serial % kPixmapCount], serial, XCB_NONE, XCB_NONE, 0, 0, XCB_NONE, XCB_NONE,
        XCB_NONE, XCB_PRESENT_OPTION_NONE, 0, 0, 0, 0, nullptr
    );
    xcb_flush(connection);
  };

  while (xcb_connection_has_error(connection) == 0) {
    std::array<pollfd, 2> descriptors{{
        {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
        {.fd = xcb_get_file_descriptor(connection), .events = POLLIN, .revents = 0},
    }};
    if (poll(descriptors.data(), descriptors.size(), -1) < 0) {
      break;
    }
    if ((descriptors[0].revents & (POLLIN | POLLHUP)) != 0) {
      std::array<char, 64> discard{};
      if (read(STDIN_FILENO, discard.data(), discard.size()) <= 0) {
        break;
      }
    }
    while (xcb_generic_event_t* event = xcb_poll_for_event(connection)) {
      const uint8_t type = event->response_type & 0x7f;
      if (type == XCB_CONFIGURE_NOTIFY) {
        const auto* configure = reinterpret_cast<xcb_configure_notify_event_t*>(event);
        if (configure->window == window && configure->width > 0 && configure->height > 0) {
          createPixmaps(configure->width, configure->height);
        }
      } else if (type == XCB_MAP_NOTIFY && !mapped) {
        mapped = true;
        std::println("ready window={}", window);
        presentNext();
      } else if (type == XCB_GE_GENERIC) {
        const auto* generic = reinterpret_cast<xcb_ge_generic_event_t*>(event);
        if (generic->extension == present->major_opcode && generic->event_type == XCB_PRESENT_COMPLETE_NOTIFY) {
          const auto* complete = reinterpret_cast<xcb_present_complete_notify_event_t*>(event);
          if (complete->kind == XCB_PRESENT_COMPLETE_KIND_PIXMAP) {
            std::println("complete {} {} {}", complete->serial, modeName(complete->mode), elapsedMs(start));
            presentNext();
          }
        }
      }
      std::free(event);
    }
  }
  xcb_disconnect(connection);
  return 0;
}
