// Takes an ext-session-lock, paints one lock surface per output, and reports
// "locked" once the compositor confirms the lock. In the default mode, any line
// on stdin unlocks the session and prints "unlocked", which is what lets a check
// compare focus before and after a real lock cycle. The deferred mode accepts
// "commit-first", "commit" and "unlock" commands. "finished" means the compositor
// refused or dropped the lock.
// LOG_LOCK_INPUT also logs keyboard input received by the real lock surfaces.

#include "ext-session-lock-v1-client-protocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <print>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

namespace {
  struct State;

  struct LockOutput {
    State* state = nullptr;
    wl_output* output = nullptr;
    wl_surface* surface = nullptr;
    ext_session_lock_surface_v1* lockSurface = nullptr;
    int width = 0;
    int height = 0;
    bool configured = false;
  };

  struct State {
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    ext_session_lock_manager_v1* manager = nullptr;
    ext_session_lock_v1* lock = nullptr;
    std::vector<LockOutput> outputs;
    bool deferCommit = false;
    bool paintBuffers = true;
    bool configuredAnnounced = false;
    bool unlockRequested = false;
    bool locked = false;
    bool finished = false;
  };

  wl_buffer* createBuffer(State& state, int width, int height) {
    const int stride = width * 4;
    const size_t size = static_cast<size_t>(stride) * static_cast<size_t>(height);
    const int fd = memfd_create("umbriel-lock-client", MFD_CLOEXEC);
    if (fd < 0) {
      return nullptr;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
      close(fd);
      return nullptr;
    }
    void* pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
      close(fd);
      return nullptr;
    }
    std::fill_n(static_cast<uint32_t*>(pixels), size / sizeof(uint32_t), 0xFF102030);
    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int>(size));
    wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    munmap(pixels, size);
    close(fd);
    return buffer;
  }

  void commitBuffer(LockOutput& entry) {
    if (!entry.configured || entry.width <= 0 || entry.height <= 0) {
      return;
    }
    wl_buffer* buffer = createBuffer(*entry.state, entry.width, entry.height);
    if (buffer != nullptr) {
      wl_surface_attach(entry.surface, buffer, 0, 0);
      wl_surface_damage_buffer(entry.surface, 0, 0, entry.width, entry.height);
    }
    wl_surface_commit(entry.surface);
  }

  // A lock surface must ack every configure and commit a buffer of the size it
  // was given, or the compositor keeps waiting and never reports the lock.
  void lockSurfaceConfigure(
      void* data, ext_session_lock_surface_v1* surface, uint32_t serial, uint32_t width, uint32_t height
  ) {
    auto& entry = *static_cast<LockOutput*>(data);
    ext_session_lock_surface_v1_ack_configure(surface, serial);
    entry.width = static_cast<int>(width);
    entry.height = static_cast<int>(height);
    entry.configured = true;

    State& state = *entry.state;
    if (state.deferCommit
        && !state.configuredAnnounced
        && std::ranges::all_of(state.outputs, [](const LockOutput& output) { return output.configured; })) {
      state.configuredAnnounced = true;
      std::println("configured");
      std::fflush(stdout);
    }
    if (state.paintBuffers) {
      commitBuffer(entry);
    }
  }
  constexpr ext_session_lock_surface_v1_listener kLockSurfaceListener = {.configure = lockSurfaceConfigure};

  void lockLocked(void* data, ext_session_lock_v1*) {
    static_cast<State*>(data)->locked = true;
    std::println("locked");
    std::fflush(stdout);
  }
  void lockFinished(void* data, ext_session_lock_v1*) {
    static_cast<State*>(data)->finished = true;
    std::println("finished");
    std::fflush(stdout);
  }
  constexpr ext_session_lock_v1_listener kLockListener = {.locked = lockLocked, .finished = lockFinished};

  constexpr wl_keyboard_listener kKeyboardListener = {
      .keymap = [](void*, wl_keyboard*, uint32_t, int32_t fd, uint32_t) { close(fd); },
      .enter = [](void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) { std::println("keyboard-enter"); },
      .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) { std::println("keyboard-leave"); },
      .key =
          [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t pressed) {
            std::println("keyboard-key code={} state={}", key, pressed != 0 ? "pressed" : "released");
            std::fflush(stdout);
          },
      .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {},
      .repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {},
  };

  constexpr wl_seat_listener kSeatListener = {
      .capabilities =
          [](void* data, wl_seat* seat, uint32_t capabilities) {
            auto& state = *static_cast<State*>(data);
            if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0 && state.keyboard == nullptr) {
              state.keyboard = wl_seat_get_keyboard(seat);
              wl_keyboard_add_listener(state.keyboard, &kKeyboardListener, &state);
            }
          },
      .name = [](void*, wl_seat*, const char*) {},
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto& state = *static_cast<State*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      state.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
      state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0 && std::getenv("LOG_LOCK_INPUT") != nullptr) {
      state.seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 5U)));
      wl_seat_add_listener(state.seat, &kSeatListener, &state);
    } else if (std::strcmp(interface, ext_session_lock_manager_v1_interface.name) == 0) {
      state.manager = static_cast<ext_session_lock_manager_v1*>(
          wl_registry_bind(registry, name, &ext_session_lock_manager_v1_interface, 1)
      );
    } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
      LockOutput entry;
      entry.state = &state;
      entry.output =
          static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 3U)));
      state.outputs.push_back(entry);
    }
  }
  void registryRemove(void*, wl_registry*, uint32_t) {}
  constexpr wl_registry_listener kRegistryListener = {.global = registryGlobal, .global_remove = registryRemove};

  void handleDeferredCommand(State& state, std::string_view command) {
    if (command == "commit-first") {
      commitBuffer(state.outputs.front());
      if (wl_display_roundtrip(state.display) >= 0) {
        std::println("committed-first");
        std::fflush(stdout);
      }
    } else if (command == "commit") {
      if (!state.paintBuffers) {
        state.paintBuffers = true;
        for (LockOutput& output : state.outputs) {
          commitBuffer(output);
        }
      }
    } else if (command == "unlock") {
      state.unlockRequested = true;
    }
  }

  // Dispatches Wayland events until the lock settles or the compositor rejects it.
  bool pumpUntilLocked(State& state) {
    while (!state.locked && !state.finished) {
      if (wl_display_dispatch(state.display) < 0) {
        return false;
      }
    }
    return state.locked;
  }

  bool waitForUnlockRequest(State& state) {
    const int displayFd = wl_display_get_fd(state.display);
    while (true) {
      wl_display_flush(state.display);
      pollfd fds[2] = {
          {.fd = displayFd, .events = POLLIN, .revents = 0},
          {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
      };
      if (poll(fds, 2, -1) < 0) {
        return false;
      }
      if ((fds[0].revents & POLLIN) != 0 && wl_display_dispatch(state.display) < 0) {
        return false;
      }
      if ((fds[1].revents & (POLLIN | POLLHUP)) != 0) {
        char buffer[64];
        const ssize_t read = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        return read > 0;
      }
      if (state.finished || (fds[0].revents & (POLLERR | POLLHUP)) != 0) {
        return false;
      }
    }
  }

  bool waitForDeferredLockAndUnlockRequest(State& state) {
    const int displayFd = wl_display_get_fd(state.display);
    std::string commands;
    while (!state.finished && !(state.locked && state.unlockRequested)) {
      wl_display_flush(state.display);
      pollfd fds[2] = {
          {.fd = displayFd, .events = POLLIN, .revents = 0},
          {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
      };
      if (poll(fds, 2, -1) < 0) {
        return false;
      }
      if ((fds[0].revents & POLLIN) != 0 && wl_display_dispatch(state.display) < 0) {
        return false;
      }
      if ((fds[1].revents & (POLLIN | POLLHUP)) != 0) {
        char buffer[64];
        const ssize_t read = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        if (read <= 0) {
          return false;
        }
        commands.append(buffer, static_cast<size_t>(read));
        size_t newline = 0;
        while ((newline = commands.find('\n')) != std::string::npos) {
          handleDeferredCommand(state, std::string_view(commands).substr(0, newline));
          commands.erase(0, newline + 1);
        }
      }
      if ((fds[0].revents & (POLLERR | POLLHUP)) != 0) {
        return false;
      }
    }
    return state.locked && state.unlockRequested;
  }
} // namespace

int main(int argc, char** argv) {
  State state;
  if (argc == 2 && std::string_view(argv[1]) == "--defer-commit") {
    state.deferCommit = true;
    state.paintBuffers = false;
  } else if (argc != 1) {
    std::println(stderr, "usage: lock-client [--defer-commit]");
    return EXIT_FAILURE;
  }
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println(stderr, "lock-client: cannot connect");
    return EXIT_FAILURE;
  }
  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, &state);
  wl_display_roundtrip(state.display);
  if (state.compositor == nullptr || state.shm == nullptr || state.manager == nullptr || state.outputs.empty()) {
    std::println(stderr, "lock-client: missing required global");
    return EXIT_FAILURE;
  }

  state.lock = ext_session_lock_manager_v1_lock(state.manager);
  ext_session_lock_v1_add_listener(state.lock, &kLockListener, &state);
  for (LockOutput& entry : state.outputs) {
    entry.surface = wl_compositor_create_surface(state.compositor);
    entry.lockSurface = ext_session_lock_v1_get_lock_surface(state.lock, entry.surface, entry.output);
    ext_session_lock_surface_v1_add_listener(entry.lockSurface, &kLockSurfaceListener, &entry);
  }
  wl_display_flush(state.display);

  if (state.deferCommit) {
    if (!waitForDeferredLockAndUnlockRequest(state)) {
      std::println(stderr, "lock-client: lost the deferred lock before unlocking");
      return EXIT_FAILURE;
    }
  } else if (!pumpUntilLocked(state)) {
    std::println(stderr, "lock-client: the session never locked");
    return EXIT_FAILURE;
  } else if (!waitForUnlockRequest(state)) {
    std::println(stderr, "lock-client: lost the lock before unlocking");
    return EXIT_FAILURE;
  }

  ext_session_lock_v1_unlock_and_destroy(state.lock);
  wl_display_roundtrip(state.display);
  std::println("unlocked");
  std::fflush(stdout);
  return EXIT_SUCCESS;
}
