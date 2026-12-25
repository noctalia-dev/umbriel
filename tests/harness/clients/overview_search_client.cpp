// Binds umbriel_overview_search_v1, enables overview search, and logs the start and key events it receives. Prints
// "ready" once search is enabled, "unavailable" if the compositor refuses the search role, and "start <text>" or
// "key <keysym> <shift>" for each search event so a check can verify what unbound overview typing reaches the shell.

#include "umbriel-overview-search-v1-client-protocol.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <print>
#include <wayland-client.h>

namespace {
  struct State {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    umbriel_overview_search_v1* search = nullptr;
    bool unavailable = false;
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto& state = *static_cast<State*>(data);
    if (std::strcmp(interface, umbriel_overview_search_v1_interface.name) != 0 || state.search != nullptr) {
      return;
    }
    state.search = static_cast<umbriel_overview_search_v1*>(
        wl_registry_bind(registry, name, &umbriel_overview_search_v1_interface, version < 1 ? version : 1)
    );
  }

  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

  constexpr wl_registry_listener kRegistryListener = {
      .global = registryGlobal,
      .global_remove = registryGlobalRemove,
  };

  void searchUnavailable(void* data, umbriel_overview_search_v1*) {
    static_cast<State*>(data)->unavailable = true;
    std::println("unavailable");
    std::fflush(stdout);
  }

  void searchStart(void*, umbriel_overview_search_v1*, const char* text) {
    std::println("start {}", text);
    std::fflush(stdout);
  }

  void searchKey(void*, umbriel_overview_search_v1*, uint32_t keysym, uint32_t shift) {
    std::println("key {} {}", keysym, shift);
    std::fflush(stdout);
  }

  constexpr umbriel_overview_search_v1_listener kSearchListener = {
      .unavailable = searchUnavailable,
      .start = searchStart,
      .key = searchKey,
  };
} // namespace

int main() {
  State state;
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println(stderr, "overview-search-client: cannot connect to WAYLAND_DISPLAY");
    return EXIT_FAILURE;
  }
  state.registry = wl_display_get_registry(state.display);
  if (state.registry == nullptr) {
    std::println(stderr, "overview-search-client: failed to create registry");
    wl_display_disconnect(state.display);
    return EXIT_FAILURE;
  }
  wl_registry_add_listener(state.registry, &kRegistryListener, &state);
  if (wl_display_roundtrip(state.display) < 0) {
    std::println(stderr, "overview-search-client: registry roundtrip failed");
    wl_registry_destroy(state.registry);
    wl_display_disconnect(state.display);
    return EXIT_FAILURE;
  }
  if (state.search == nullptr) {
    std::println(stderr, "overview-search-client: compositor is missing umbriel_overview_search_v1");
    wl_registry_destroy(state.registry);
    wl_display_disconnect(state.display);
    return EXIT_FAILURE;
  }
  umbriel_overview_search_v1_add_listener(state.search, &kSearchListener, &state);
  umbriel_overview_search_v1_set_enabled(state.search, 1);
  if (wl_display_roundtrip(state.display) < 0) {
    std::println(stderr, "overview-search-client: failed to enable search");
    wl_registry_destroy(state.registry);
    wl_display_disconnect(state.display);
    return EXIT_FAILURE;
  }
  if (state.unavailable) {
    wl_registry_destroy(state.registry);
    wl_display_disconnect(state.display);
    return EXIT_FAILURE;
  }
  std::println("ready");
  std::fflush(stdout);
  while (wl_display_dispatch(state.display) >= 0) {
  }
  umbriel_overview_search_v1_destroy(state.search);
  wl_registry_destroy(state.registry);
  wl_display_disconnect(state.display);
  return EXIT_SUCCESS;
}
