// Maps a plain xdg toplevel and logs every seat input event it receives, so
// checks can assert which keys and buttons reach a focused surface, and where
// the surface believes the pointer is when a button is pressed. With
// EXPORT_TOPLEVEL set it also exports the toplevel through xdg-foreign and
// prints the handle, so another client can parent a dialog to it. With
// HOLD_RESIZE set it leaves any configure that resizes the mapped window
// unanswered until a byte arrives on stdin, so the window keeps its size while
// the resize stays pending. POINTER_CONSTRAINT_CONTROL accepts l/c/u to lock/confine/unconstrain
// and p to report pointer position. Use h to lock with a centered hint and m to move that hint under the same lock.
// c confines to the left half; o does the same with a oneshot lifetime, and L locks with that region. r moves the
// region of the current constraint to the right half, t to a small box near the top-left corner, and T to a
// larger box there.
// w and W warp the pointer to a quarter and three quarters of the window, z warps to its top-left corner, b does w
// with a bad serial, and n and N warp past the left and right edges.
// SHORTCUTS_INHIBIT_CONTROL accepts i/u to create/destroy a shortcut inhibitor.
// LOG_SWIPES logs the touchpad swipes the pointer focus receives.
// REDRAW_CONTROL accepts a byte on stdin to commit another frame at the current size.
// TEXT_INPUT_LATE_STATE (with ENABLE_TEXT_INPUT) sets surrounding text and content type in a
// commit after the one that enables the text input, as Chromium does.

#include "keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "pointer-gestures-unstable-v1-client-protocol.h"
#include "pointer-warp-v1-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "xdg-foreign-unstable-v2-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <poll.h>
#include <print>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

namespace {
  constexpr uint32_t kLeftButton = 0x110;

  enum class PressAction {
    None,
    Move,
    MoveOnMotion,
    ResizeRight,
  };

  struct State {
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    wl_seat* seat = nullptr;
    xdg_wm_base* wmBase = nullptr;
    zxdg_exporter_v2* exporter = nullptr;
    zwp_keyboard_shortcuts_inhibit_manager_v1* shortcutsInhibitManager = nullptr;
    zwp_keyboard_shortcuts_inhibitor_v1* shortcutsInhibitor = nullptr;
    bool shortcutsControl = false;
    bool redrawControl = false;
    zwp_text_input_manager_v3* textInputManager = nullptr;
    zwp_text_input_v3* textInput = nullptr;
    bool constraintControl = false;
    zwp_pointer_constraints_v1* constraints = nullptr;
    wp_pointer_warp_v1* pointerWarp = nullptr;
    zwp_relative_pointer_manager_v1* relativeManager = nullptr;
    zwp_relative_pointer_v1* relative = nullptr;
    zwp_pointer_gestures_v1* gestures = nullptr;
    zwp_pointer_gesture_swipe_v1* swipe = nullptr;
    zwp_locked_pointer_v1* locked = nullptr;
    zwp_confined_pointer_v1* confined = nullptr;
    wl_pointer* pointer = nullptr;
    wl_keyboard* keyboard = nullptr;
    wl_surface* surface = nullptr;
    xdg_surface* xdgSurface = nullptr;
    xdg_toplevel* toplevel = nullptr;
    wl_buffer* buffer = nullptr;
    void* pixels = MAP_FAILED;
    size_t size = 0;
    // Until the compositor configures a size, ask for something wide enough
    // that a tiled column is not narrower than the layout's own choice.
    int width = 640;
    int height = 480;
    // A configure asked for a size the current buffer does not have.
    bool resizePending = true;
    bool holdResize = false;
    bool mapped = false;
    std::optional<uint32_t> heldSerial;
    PressAction pressAction = PressAction::None;
    bool actionRequested = false;
    std::optional<uint32_t> moveSerial;
    bool useTextInput = false;
    bool lateTextInputState = false;
    bool logModifiers = false;
    bool logPointerInput = false;
    bool logSwipes = false;
    // Surface-local pointer position from the latest enter or motion.
    double pointerX = 0;
    double pointerY = 0;
    uint32_t pointerEnterSerial = 0;
  };

  const char* keyStateName(uint32_t value) { return value == WL_KEYBOARD_KEY_STATE_PRESSED ? "pressed" : "released"; }

  const char* buttonStateName(uint32_t value) {
    return value == WL_POINTER_BUTTON_STATE_PRESSED ? "pressed" : "released";
  }

  void keyboardKeymap(void*, wl_keyboard*, uint32_t, int32_t fd, uint32_t) { close(fd); }

  void keyboardEnter(void*, wl_keyboard*, uint32_t, wl_surface*, wl_array* keys) {
    const size_t count = keys->size / sizeof(uint32_t);
    std::string line = std::format("keyboard-enter keys={}", count);
    const auto* codes = static_cast<const uint32_t*>(keys->data);
    for (size_t index = 0; index < count; ++index) {
      line += std::format(" code={}", codes[index]);
    }
    std::println("{}", line);
  }

  void keyboardLeave(void*, wl_keyboard*, uint32_t, wl_surface*) { std::println("keyboard-leave"); }

  void keyboardKey(void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t keyState) {
    std::println("keyboard-key code={} state={}", key, keyStateName(keyState));
  }

  void keyboardModifiers(
      void* data, wl_keyboard*, uint32_t, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group
  ) {
    const auto& state = *static_cast<State*>(data);
    if (state.logModifiers) {
      std::println("keyboard-modifiers depressed={} latched={} locked={} group={}", depressed, latched, locked, group);
    }
  }
  void keyboardRepeatInfo(void*, wl_keyboard*, int32_t, int32_t) {}

  constexpr wl_keyboard_listener kKeyboardListener = {
      .keymap = keyboardKeymap,
      .enter = keyboardEnter,
      .leave = keyboardLeave,
      .key = keyboardKey,
      .modifiers = keyboardModifiers,
      .repeat_info = keyboardRepeatInfo,
  };

  void textInputEnter(void* data, zwp_text_input_v3* textInput, wl_surface* surface) {
    auto& state = *static_cast<State*>(data);
    if (surface != state.surface) {
      return;
    }
    zwp_text_input_v3_enable(textInput);
    zwp_text_input_v3_commit(textInput);
    if (state.lateTextInputState) {
      zwp_text_input_v3_set_surrounding_text(textInput, "late text", 9, 9);
      zwp_text_input_v3_set_content_type(
          textInput, ZWP_TEXT_INPUT_V3_CONTENT_HINT_SPELLCHECK, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_URL
      );
      zwp_text_input_v3_commit(textInput);
    }
    std::println("text-input-enter");
  }

  void textInputLeave(void*, zwp_text_input_v3* textInput, wl_surface*) {
    zwp_text_input_v3_disable(textInput);
    zwp_text_input_v3_commit(textInput);
    std::println("text-input-leave");
  }

  void textInputPreeditString(void*, zwp_text_input_v3*, const char*, int32_t, int32_t) {}
  void textInputCommitString(void*, zwp_text_input_v3*, const char*) {}
  void textInputDeleteSurroundingText(void*, zwp_text_input_v3*, uint32_t, uint32_t) {}
  void textInputDone(void*, zwp_text_input_v3*, uint32_t) {}

  constexpr zwp_text_input_v3_listener kTextInputListener = {
      .enter = textInputEnter,
      .leave = textInputLeave,
      .preedit_string = textInputPreeditString,
      .commit_string = textInputCommitString,
      .delete_surrounding_text = textInputDeleteSurroundingText,
      .done = textInputDone,
      .action = nullptr,
      .language = nullptr,
      .preedit_hint = nullptr,
  };

  void shortcutsInhibitorActive(void*, zwp_keyboard_shortcuts_inhibitor_v1*) {
    std::println("shortcuts-inhibitor active");
  }

  void shortcutsInhibitorInactive(void*, zwp_keyboard_shortcuts_inhibitor_v1*) {
    std::println("shortcuts-inhibitor inactive");
  }

  constexpr zwp_keyboard_shortcuts_inhibitor_v1_listener kShortcutsInhibitorListener = {
      .active = shortcutsInhibitorActive,
      .inactive = shortcutsInhibitorInactive,
  };

  void shortcutsCommand(State& state, char command) {
    if (command != 'i' && command != 'u') {
      return;
    }
    if (command == 'i' && state.shortcutsInhibitor == nullptr) {
      state.shortcutsInhibitor = zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(
          state.shortcutsInhibitManager, state.surface, state.seat
      );
      zwp_keyboard_shortcuts_inhibitor_v1_add_listener(state.shortcutsInhibitor, &kShortcutsInhibitorListener, &state);
    } else if (command == 'u' && state.shortcutsInhibitor != nullptr) {
      zwp_keyboard_shortcuts_inhibitor_v1_destroy(state.shortcutsInhibitor);
      state.shortcutsInhibitor = nullptr;
    }
    wl_display_roundtrip(state.display);
    std::println("shortcuts-command {}", command);
  }

  constexpr zwp_locked_pointer_v1_listener kLockedListener = {
      .locked = [](void*, zwp_locked_pointer_v1*) { std::println("pointer-locked"); },
      .unlocked = [](void*, zwp_locked_pointer_v1*) { std::println("pointer-unlocked"); },
  };
  constexpr zwp_confined_pointer_v1_listener kConfinedListener = {
      .confined = [](void*, zwp_confined_pointer_v1*) { std::println("pointer-confined"); },
      .unconfined = [](void*, zwp_confined_pointer_v1*) { std::println("pointer-unconfined"); },
  };
  constexpr zwp_relative_pointer_v1_listener kRelativeListener = {
      .relative_motion = [](void*, zwp_relative_pointer_v1*, uint32_t, uint32_t, wl_fixed_t dx, wl_fixed_t dy,
                            wl_fixed_t, wl_fixed_t) {
        std::println("relative-motion x={:.0f} y={:.0f}", wl_fixed_to_double(dx), wl_fixed_to_double(dy));
      },
  };

  constexpr zwp_pointer_gesture_swipe_v1_listener kSwipeListener = {
      .begin = [](void*, zwp_pointer_gesture_swipe_v1*, uint32_t, uint32_t, wl_surface*,
                  uint32_t fingers) { std::println("swipe-begin fingers={}", fingers); },
      .update = [](void*, zwp_pointer_gesture_swipe_v1*, uint32_t, wl_fixed_t,
                   wl_fixed_t) { std::println("swipe-update"); },
      .end = [](void*, zwp_pointer_gesture_swipe_v1*, uint32_t, uint32_t,
                int32_t cancelled) { std::println("swipe-end cancelled={}", cancelled); },
  };

  void constraintCommand(State& state, char command) {
    if (command == 'p') {
      wl_display_roundtrip(state.display);
      std::println("pointer-position x={:.0f} y={:.0f}", state.pointerX, state.pointerY);
      return;
    }
    if ((command == 'w' || command == 'W' || command == 'b' || command == 'n' || command == 'N' || command == 'z')
        && state.pointerWarp != nullptr
        && state.pointer != nullptr) {
      int targetX = state.width / 4;
      int targetY = state.height / 4;
      uint32_t serial = state.pointerEnterSerial;
      if (command == 'W') {
        targetX = (state.width * 3) / 4;
        targetY = (state.height * 3) / 4;
      } else if (command == 'b') {
        serial = state.pointerEnterSerial + 10000U;
      } else if (command == 'z') {
        targetX = 0;
        targetY = 0;
      } else if (command == 'n') {
        targetX = -10;
        targetY = 10;
      } else if (command == 'N') {
        targetX = state.width + 10;
        targetY = 10;
      }
      wp_pointer_warp_v1_warp_pointer(
          state.pointerWarp, state.surface, state.pointer, wl_fixed_from_int(targetX), wl_fixed_from_int(targetY),
          serial
      );
      wl_display_roundtrip(state.display);
      std::println("constraint-command {}", command);
      return;
    }
    if (command == 'm' && state.locked != nullptr) {
      zwp_locked_pointer_v1_set_cursor_position_hint(
          state.locked, wl_fixed_from_int(state.width / 2 + 16), wl_fixed_from_int(state.height / 2 + 4)
      );
      wl_surface_commit(state.surface);
      wl_display_roundtrip(state.display);
      std::println("constraint-command {}", command);
      return;
    }
    if ((command == 'r' || command == 't' || command == 'T')
        && (state.confined != nullptr || state.locked != nullptr)) {
      wl_region* region = wl_compositor_create_region(state.compositor);
      if (command == 't') {
        wl_region_add(region, 20, 20, 40, 40);
      } else if (command == 'T') {
        wl_region_add(region, 0, 0, 300, 300);
      } else {
        wl_region_add(region, state.width / 2, 0, state.width - (state.width / 2), state.height);
      }
      if (state.confined != nullptr) {
        zwp_confined_pointer_v1_set_region(state.confined, region);
      } else {
        zwp_locked_pointer_v1_set_region(state.locked, region);
      }
      wl_region_destroy(region);
      wl_surface_commit(state.surface);
      wl_display_roundtrip(state.display);
      std::println("constraint-command {}", command);
      return;
    }
    if (command != 'l' && command != 'L' && command != 'h' && command != 'c' && command != 'o' && command != 'u') {
      return;
    }
    if (state.locked != nullptr) {
      zwp_locked_pointer_v1_destroy(state.locked);
      state.locked = nullptr;
    }
    if (state.confined != nullptr) {
      zwp_confined_pointer_v1_destroy(state.confined);
      state.confined = nullptr;
    }
    if (command == 'l' || command == 'L' || command == 'h') {
      wl_region* region = nullptr;
      if (command == 'L') {
        region = wl_compositor_create_region(state.compositor);
        wl_region_add(region, 0, 0, state.width / 2, state.height);
      }
      state.locked = zwp_pointer_constraints_v1_lock_pointer(
          state.constraints, state.surface, state.pointer, region, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT
      );
      if (region != nullptr) {
        wl_region_destroy(region);
      }
      zwp_locked_pointer_v1_add_listener(state.locked, &kLockedListener, nullptr);
      if (command == 'h') {
        zwp_locked_pointer_v1_set_cursor_position_hint(
            state.locked, wl_fixed_from_int(state.width / 2), wl_fixed_from_int(state.height / 2)
        );
      }
    } else if (command == 'c' || command == 'o') {
      wl_region* region = wl_compositor_create_region(state.compositor);
      wl_region_add(region, 0, 0, state.width / 2, state.height);
      state.confined = zwp_pointer_constraints_v1_confine_pointer(
          state.constraints, state.surface, state.pointer, region,
          command == 'o' ? ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT : ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT
      );
      wl_region_destroy(region);
      zwp_confined_pointer_v1_add_listener(state.confined, &kConfinedListener, nullptr);
    }
    wl_surface_commit(state.surface);
    wl_display_roundtrip(state.display);
    std::println("constraint-command {}", command);
  }

  void pointerEnter(void* data, wl_pointer*, uint32_t serial, wl_surface*, wl_fixed_t sx, wl_fixed_t sy) {
    auto& state = *static_cast<State*>(data);
    state.pointerEnterSerial = serial;
    state.pointerX = wl_fixed_to_double(sx);
    state.pointerY = wl_fixed_to_double(sy);
    std::println("pointer-enter");
  }

  void pointerLeave(void*, wl_pointer*, uint32_t, wl_surface*) { std::println("pointer-leave"); }

  // Motion is deliberately silent: a single pointer move floods the log the
  // checks parse.
  void pointerMotion(void* data, wl_pointer*, uint32_t, wl_fixed_t sx, wl_fixed_t sy) {
    auto& state = *static_cast<State*>(data);
    const bool moved = state.pointerX != wl_fixed_to_double(sx) || state.pointerY != wl_fixed_to_double(sy);
    state.pointerX = wl_fixed_to_double(sx);
    state.pointerY = wl_fixed_to_double(sy);
    if (state.logPointerInput) {
      std::println("pointer-motion x={:.3f} y={:.3f}", state.pointerX, state.pointerY);
    }
    if (state.moveSerial && !state.actionRequested && moved) {
      state.actionRequested = true;
      xdg_toplevel_move(state.toplevel, state.seat, *state.moveSerial);
      std::println("move-requested");
    }
  }

  void pointerButton(void* data, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t buttonState) {
    auto& state = *static_cast<State*>(data);
    std::println("pointer-button code={} state={}", button, buttonStateName(buttonState));
    if (button == kLeftButton && buttonState == WL_POINTER_BUTTON_STATE_RELEASED) {
      state.moveSerial.reset();
    }
    if (buttonState == WL_POINTER_BUTTON_STATE_PRESSED) {
      std::println("press-position x={:.0f} y={:.0f}", state.pointerX, state.pointerY);
    }
    if (state.pressAction != PressAction::None
        && !state.actionRequested
        && button == kLeftButton
        && buttonState == WL_POINTER_BUTTON_STATE_PRESSED) {
      if (state.pressAction == PressAction::MoveOnMotion) {
        state.moveSerial = serial;
        return;
      }
      state.actionRequested = true;
      if (state.pressAction == PressAction::Move) {
        xdg_toplevel_move(state.toplevel, state.seat, serial);
        std::println("move-requested");
      } else {
        xdg_toplevel_resize(state.toplevel, state.seat, serial, XDG_TOPLEVEL_RESIZE_EDGE_RIGHT);
        std::println("resize-requested edge=right");
      }
    }
  }

  void pointerAxis(void* data, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t value) {
    if (static_cast<State*>(data)->logPointerInput) {
      std::println("pointer-axis axis={} value={:.3f}", axis, wl_fixed_to_double(value));
    }
  }
  void pointerFrame(void*, wl_pointer*) {}
  void pointerAxisSource(void*, wl_pointer*, uint32_t) {}
  void pointerAxisStop(void*, wl_pointer*, uint32_t, uint32_t) {}
  void pointerAxisDiscrete(void*, wl_pointer*, uint32_t, int32_t) {}
  void pointerAxisValue120(void*, wl_pointer*, uint32_t, int32_t) {}
  void pointerAxisRelativeDirection(void*, wl_pointer*, uint32_t, uint32_t) {}
#ifdef WL_POINTER_WARP_SINCE_VERSION
  void pointerWarp(void*, wl_pointer*, wl_fixed_t, wl_fixed_t) {}
#endif

  constexpr wl_pointer_listener kPointerListener = {
      .enter = pointerEnter,
      .leave = pointerLeave,
      .motion = pointerMotion,
      .button = pointerButton,
      .axis = pointerAxis,
      .frame = pointerFrame,
      .axis_source = pointerAxisSource,
      .axis_stop = pointerAxisStop,
      .axis_discrete = pointerAxisDiscrete,
      .axis_value120 = pointerAxisValue120,
      .axis_relative_direction = pointerAxisRelativeDirection,
#ifdef WL_POINTER_WARP_SINCE_VERSION
      .warp = pointerWarp,
#endif
  };

  // The harness creates and destroys virtual input devices while the client
  // runs, so capabilities appear and disappear rather than staying constant.
  void seatCapabilities(void* data, wl_seat* seat, uint32_t capabilities) {
    auto& state = *static_cast<State*>(data);
    const bool hasPointer = (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0;
    if (hasPointer && state.pointer == nullptr) {
      state.pointer = wl_seat_get_pointer(seat);
      wl_pointer_add_listener(state.pointer, &kPointerListener, &state);
      if (state.constraintControl) {
        state.relative = zwp_relative_pointer_manager_v1_get_relative_pointer(state.relativeManager, state.pointer);
        zwp_relative_pointer_v1_add_listener(state.relative, &kRelativeListener, nullptr);
      }
      if (state.gestures != nullptr) {
        state.swipe = zwp_pointer_gestures_v1_get_swipe_gesture(state.gestures, state.pointer);
        zwp_pointer_gesture_swipe_v1_add_listener(state.swipe, &kSwipeListener, nullptr);
      }
    } else if (!hasPointer && state.pointer != nullptr) {
      if (state.relative != nullptr) {
        zwp_relative_pointer_v1_destroy(state.relative);
        state.relative = nullptr;
      }
      if (state.swipe != nullptr) {
        zwp_pointer_gesture_swipe_v1_destroy(state.swipe);
        state.swipe = nullptr;
      }
      wl_pointer_release(state.pointer);
      state.pointer = nullptr;
    }
    const bool hasKeyboard = (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    if (hasKeyboard && state.keyboard == nullptr) {
      state.keyboard = wl_seat_get_keyboard(seat);
      wl_keyboard_add_listener(state.keyboard, &kKeyboardListener, &state);
    } else if (!hasKeyboard && state.keyboard != nullptr) {
      wl_keyboard_release(state.keyboard);
      state.keyboard = nullptr;
    }
  }

  void seatName(void*, wl_seat*, const char*) {}

  constexpr wl_seat_listener kSeatListener = {
      .capabilities = seatCapabilities,
      .name = seatName,
  };

  // Allocates the buffer for the current configured size, replacing any
  // previous one.
  bool createBuffer(State& state) {
    const int stride = state.width * 4;
    const size_t size = static_cast<size_t>(stride) * static_cast<size_t>(state.height);
    const int fd = memfd_create("umbriel-seat-log-client", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) < 0) {
      return false;
    }
    void* pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
      close(fd);
      return false;
    }
    std::fill_n(static_cast<uint32_t*>(pixels), size / sizeof(uint32_t), 0xFF3388CC);
    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int>(size));
    wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, state.width, state.height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (buffer == nullptr) {
      munmap(pixels, size);
      return false;
    }
    if (state.buffer != nullptr) {
      wl_buffer_destroy(state.buffer);
    }
    if (state.pixels != MAP_FAILED) {
      munmap(state.pixels, state.size);
    }
    state.buffer = buffer;
    state.pixels = pixels;
    state.size = size;
    return true;
  }

  void wmBasePing(void*, xdg_wm_base* base, uint32_t serial) { xdg_wm_base_pong(base, serial); }
  constexpr xdg_wm_base_listener kWmBaseListener = {.ping = wmBasePing};

  void exportedHandle(void*, zxdg_exported_v2*, const char* handle) { std::println("exported handle={}", handle); }
  constexpr zxdg_exported_v2_listener kExportedListener = {.handle = exportedHandle};

  void answerConfigure(State& state, uint32_t serial) {
    xdg_surface_ack_configure(state.xdgSurface, serial);
    if (state.resizePending && !createBuffer(state)) {
      return;
    }
    state.resizePending = false;
    state.mapped = true;
    wl_surface_attach(state.surface, state.buffer, 0, 0);
    wl_surface_damage_buffer(state.surface, 0, 0, state.width, state.height);
    wl_surface_commit(state.surface);
  }

  void xdgConfigure(void* data, xdg_surface*, uint32_t serial) {
    auto& state = *static_cast<State*>(data);
    if (state.holdResize && state.mapped && state.resizePending) {
      state.heldSerial = serial;
      return;
    }
    answerConfigure(state, serial);
  }
  constexpr xdg_surface_listener kXdgListener = {.configure = xdgConfigure};

  // The window is tiled, so the buffer follows the size the compositor asks
  // for. A client that keeps its own size is placed inside the tile instead,
  // which puts its surface somewhere the checks cannot compute.
  void toplevelConfigure(void* data, xdg_toplevel*, int32_t width, int32_t height, wl_array*) {
    auto& state = *static_cast<State*>(data);
    if (width <= 0 || height <= 0 || (width == state.width && height == state.height)) {
      return;
    }
    state.width = width;
    state.height = height;
    state.resizePending = true;
  }
  void toplevelClose(void*, xdg_toplevel*) {}
  void toplevelConfigureBounds(void*, xdg_toplevel*, int32_t, int32_t) {}
  void toplevelWmCapabilities(void*, xdg_toplevel*, wl_array*) {}
  constexpr xdg_toplevel_listener kToplevelListener = {
      .configure = toplevelConfigure,
      .close = toplevelClose,
      .configure_bounds = toplevelConfigureBounds,
      .wm_capabilities = toplevelWmCapabilities,
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto& state = *static_cast<State*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      state.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
      state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
      state.seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 5U)));
      wl_seat_add_listener(state.seat, &kSeatListener, &state);
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
      state.wmBase = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
      xdg_wm_base_add_listener(state.wmBase, &kWmBaseListener, &state);
    } else if (std::strcmp(interface, zxdg_exporter_v2_interface.name) == 0) {
      state.exporter = static_cast<zxdg_exporter_v2*>(wl_registry_bind(registry, name, &zxdg_exporter_v2_interface, 1));
    } else if (std::strcmp(interface, zwp_keyboard_shortcuts_inhibit_manager_v1_interface.name) == 0) {
      state.shortcutsInhibitManager = static_cast<zwp_keyboard_shortcuts_inhibit_manager_v1*>(
          wl_registry_bind(registry, name, &zwp_keyboard_shortcuts_inhibit_manager_v1_interface, std::min(version, 1U))
      );
    } else if (state.constraintControl && std::strcmp(interface, zwp_pointer_constraints_v1_interface.name) == 0) {
      state.constraints = static_cast<zwp_pointer_constraints_v1*>(
          wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1)
      );
    } else if (state.constraintControl && std::strcmp(interface, wp_pointer_warp_v1_interface.name) == 0) {
      state.pointerWarp =
          static_cast<wp_pointer_warp_v1*>(wl_registry_bind(registry, name, &wp_pointer_warp_v1_interface, 1));
    } else if (state.constraintControl && std::strcmp(interface, zwp_relative_pointer_manager_v1_interface.name) == 0) {
      state.relativeManager = static_cast<zwp_relative_pointer_manager_v1*>(
          wl_registry_bind(registry, name, &zwp_relative_pointer_manager_v1_interface, 1)
      );
    } else if (state.logSwipes && std::strcmp(interface, zwp_pointer_gestures_v1_interface.name) == 0) {
      state.gestures = static_cast<zwp_pointer_gestures_v1*>(
          wl_registry_bind(registry, name, &zwp_pointer_gestures_v1_interface, 1)
      );
    } else if (state.useTextInput && std::strcmp(interface, zwp_text_input_manager_v3_interface.name) == 0) {
      state.textInputManager = static_cast<zwp_text_input_manager_v3*>(
          wl_registry_bind(registry, name, &zwp_text_input_manager_v3_interface, std::min(version, 1U))
      );
    }
  }
  void registryRemove(void*, wl_registry*, uint32_t) {}
  constexpr wl_registry_listener kRegistryListener = {.global = registryGlobal, .global_remove = registryRemove};

} // namespace

int main(int argc, char** argv) {
  // Checks tail this log while the client keeps running, so a full stdio buffer
  // would hide events until exit.
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc > 3) {
    std::println(stderr, "usage: {} [title] [move-on-press|move-on-motion|resize-on-press]", argv[0]);
    return EXIT_FAILURE;
  }
  const char* title = argc > 1 ? argv[1] : "seat-log-client";
  const std::string_view mode = argc > 2 ? argv[2] : "";
  if (!mode.empty() && mode != "move-on-press" && mode != "move-on-motion" && mode != "resize-on-press") {
    std::println(stderr, "seat-log-client: unknown mode '{}'", mode);
    return EXIT_FAILURE;
  }

  State state;
  state.constraintControl = std::getenv("POINTER_CONSTRAINT_CONTROL") != nullptr;
  state.shortcutsControl = std::getenv("SHORTCUTS_INHIBIT_CONTROL") != nullptr;
  state.redrawControl = std::getenv("REDRAW_CONTROL") != nullptr;
  state.holdResize = std::getenv("HOLD_RESIZE") != nullptr;
  state.useTextInput = std::getenv("ENABLE_TEXT_INPUT") != nullptr;
  state.lateTextInputState = std::getenv("TEXT_INPUT_LATE_STATE") != nullptr;
  state.logModifiers = std::getenv("LOG_MODIFIERS") != nullptr;
  state.logPointerInput = std::getenv("LOG_POINTER_INPUT") != nullptr;
  state.logSwipes = std::getenv("LOG_SWIPES") != nullptr;
  if (mode == "move-on-press") {
    state.pressAction = PressAction::Move;
  } else if (mode == "move-on-motion") {
    state.pressAction = PressAction::MoveOnMotion;
  } else if (mode == "resize-on-press") {
    state.pressAction = PressAction::ResizeRight;
  }
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println(stderr, "seat-log-client: cannot connect to a Wayland display");
    return EXIT_FAILURE;
  }
  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, &state);
  wl_display_roundtrip(state.display);
  if (state.compositor == nullptr || state.shm == nullptr || state.seat == nullptr || state.wmBase == nullptr) {
    std::println(stderr, "seat-log-client: missing required Wayland globals");
    return EXIT_FAILURE;
  }
  if (state.useTextInput) {
    if (state.textInputManager == nullptr) {
      std::println(stderr, "seat-log-client: compositor is missing zwp_text_input_manager_v3");
      return EXIT_FAILURE;
    }
    state.textInput = zwp_text_input_manager_v3_get_text_input(state.textInputManager, state.seat);
    zwp_text_input_v3_add_listener(state.textInput, &kTextInputListener, &state);
  }

  state.surface = wl_compositor_create_surface(state.compositor);
  state.xdgSurface = xdg_wm_base_get_xdg_surface(state.wmBase, state.surface);
  xdg_surface_add_listener(state.xdgSurface, &kXdgListener, &state);
  state.toplevel = xdg_surface_get_toplevel(state.xdgSurface);
  xdg_toplevel_add_listener(state.toplevel, &kToplevelListener, &state);
  xdg_toplevel_set_title(state.toplevel, title);
  if (const char* appId = std::getenv("SEAT_LOG_APP_ID")) {
    xdg_toplevel_set_app_id(state.toplevel, appId);
  }
  if ((state.shortcutsControl || std::getenv("INHIBIT_SHORTCUTS") != nullptr)
      && state.shortcutsInhibitManager == nullptr) {
    std::println(stderr, "seat-log-client: compositor is missing zwp_keyboard_shortcuts_inhibit_manager_v1");
    return EXIT_FAILURE;
  }
  if (std::getenv("INHIBIT_SHORTCUTS") != nullptr) {
    state.shortcutsInhibitor = zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(
        state.shortcutsInhibitManager, state.surface, state.seat
    );
    zwp_keyboard_shortcuts_inhibitor_v1_add_listener(state.shortcutsInhibitor, &kShortcutsInhibitorListener, &state);
  }
  wl_surface_commit(state.surface);
  if (std::getenv("EXPORT_TOPLEVEL") != nullptr) {
    if (state.exporter == nullptr) {
      std::println(stderr, "seat-log-client: compositor is missing zxdg_exporter_v2");
      return EXIT_FAILURE;
    }
    zxdg_exported_v2_add_listener(
        zxdg_exporter_v2_export_toplevel(state.exporter, state.surface), &kExportedListener, nullptr
    );
  }

  const int displayFd = wl_display_get_fd(state.display);
  while (true) {
    wl_display_flush(state.display);
    pollfd sources[2] = {
        {.fd = displayFd, .events = POLLIN, .revents = 0},
        {.fd = (state.holdResize || state.constraintControl || state.shortcutsControl || state.redrawControl)
             ? STDIN_FILENO
             : -1,
         .events = POLLIN,
         .revents = 0},
    };
    if (poll(sources, 2, -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if ((sources[0].revents & POLLIN) != 0 && wl_display_dispatch(state.display) < 0) {
      break;
    }
    if ((sources[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
      break;
    }
    if ((sources[1].revents & (POLLIN | POLLHUP)) != 0) {
      char command = 0;
      [[maybe_unused]] const ssize_t bytes = read(STDIN_FILENO, &command, 1);
      if (state.redrawControl && bytes > 0) {
        wl_surface_attach(state.surface, state.buffer, 0, 0);
        wl_surface_damage_buffer(state.surface, 0, 0, state.width, state.height);
        wl_surface_commit(state.surface);
        wl_display_roundtrip(state.display);
        std::println("redrawn");
        continue;
      }
      if (state.constraintControl && bytes > 0) {
        constraintCommand(state, command);
        continue;
      }
      if (state.shortcutsControl && bytes > 0) {
        shortcutsCommand(state, command);
        continue;
      }
      if (bytes <= 0) {
        state.redrawControl = false;
        state.constraintControl = false;
        state.shortcutsControl = false;
      }
      state.holdResize = false;
      if (state.heldSerial) {
        answerConfigure(state, *state.heldSerial);
      }
    }
  }
  return EXIT_SUCCESS;
}
