#include "input/surface_layouts.h"

#include "check.h"
#include "wlr.h"

namespace {

  struct TestSurface {
    TestSurface() { wlr_addon_set_init(&surface.addons); }

    wlr_surface surface{};
  };

} // namespace

UMBRIEL_TEST(remembersNamedLayoutsPerSurface) {
  TestSurface first;
  TestSurface second;
  umbriel::SurfaceLayoutMemory memory;

  CHECK(!memory.recall(&first.surface).has_value());
  memory.remember(&first.surface, "English (US)");
  memory.remember(&second.surface, "German");

  CHECK_EQ(memory.size(), size_t{2});
  CHECK_EQ(memory.recall(&first.surface), std::optional<std::string_view>{"English (US)"});
  CHECK_EQ(memory.recall(&second.surface), std::optional<std::string_view>{"German"});

  memory.remember(&first.surface, "Persian");
  CHECK_EQ(memory.recall(&first.surface), std::optional<std::string_view>{"Persian"});
}

UMBRIEL_TEST(forgetsDestroyedSurfaces) {
  umbriel::SurfaceLayoutMemory memory;
  TestSurface first;
  TestSurface second;
  memory.remember(&first.surface, "English (US)");
  memory.remember(&second.surface, "German");

  wlr_addon_set_finish(&first.surface.addons);

  CHECK_EQ(memory.size(), size_t{1});
  CHECK(!memory.recall(&first.surface).has_value());
  CHECK_EQ(memory.recall(&second.surface), std::optional<std::string_view>{"German"});

  memory.clear();
  CHECK_EQ(memory.size(), size_t{0});
  wlr_addon_set_finish(&second.surface.addons);
}

// Issue #1004: focus can leave a surface from inside its destroy signal, which
// remembers its layout after the signal stopped calling new listeners.
UMBRIEL_TEST(forgetsSurfacesRememberedDuringDestroy) {
  umbriel::SurfaceLayoutMemory memory;
  TestSurface surface;
  wl_signal_init(&surface.surface.events.destroy);
  struct Focus {
    umbriel::SurfaceLayoutMemory* memory;
    wl_listener leave;
  } focus{.memory = &memory, .leave = {}};
  focus.leave.notify = [](wl_listener* listener, void* data) {
    Focus* owner = nullptr;
    owner = wl_container_of(listener, owner, leave);
    owner->memory->remember(static_cast<wlr_surface*>(data), "German");
  };
  wl_signal_add(&surface.surface.events.destroy, &focus.leave);

  // wlr_surface's destroy order: emit the signal, then finish the addons.
  wl_signal_emit_mutable(&surface.surface.events.destroy, &surface.surface);
  CHECK_EQ(memory.size(), size_t{1});
  wl_list_remove(&focus.leave.link);
  wlr_addon_set_finish(&surface.surface.addons);

  CHECK_EQ(memory.size(), size_t{0});
}

int main() { return RUN_TESTS(); }
