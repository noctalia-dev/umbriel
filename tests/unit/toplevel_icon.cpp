#include "check.h"
#include "scene/cairo_buffer.h"
#include "server/toplevel_icon_protocol.h"
#include "view/view.h"

#include <memory>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_xdg_toplevel_icon_v1.h>
}

UMBRIEL_TEST(protocolShutdownBeforeDisplayDestroy) {
  wl_display* display = wl_display_create();
  CHECK(display != nullptr);

  auto protocol = std::make_unique<umbriel::ToplevelIconProtocol>(display);
  wl_display_destroy_clients(display);
  protocol.reset();
  wl_display_destroy(display);
}

UMBRIEL_TEST(selectBestIconBufferPrefersHigherPixelResolutionOverScale) {
  auto makeBuffer = [](int side) {
    return std::unique_ptr<wlr_buffer, decltype(&wlr_buffer_drop)>(
        umbriel::createCairoBuffer(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, side, side)), wlr_buffer_drop
    );
  };
  const auto buf48 = makeBuffer(48);
  const auto buf32 = makeBuffer(32);

  wlr_xdg_toplevel_icon_v1_buffer entry48{};
  entry48.buffer = buf48.get();
  entry48.scale = 1;

  wlr_xdg_toplevel_icon_v1_buffer entry32{};
  entry32.buffer = buf32.get();
  entry32.scale = 2;

  // 48x48 @1 before 32x32 @2: 48x48 has more pixels (2304 > 1024) despite lower scale.
  wlr_xdg_toplevel_icon_v1 iconA{};
  wl_list_init(&iconA.buffers);
  wl_list_insert(&iconA.buffers, &entry32.link);
  wl_list_insert(&iconA.buffers, &entry48.link);

  const wlr_xdg_toplevel_icon_v1_buffer* bestA = umbriel::View::selectBestIconBuffer(&iconA);
  CHECK(bestA == &entry48);
  CHECK(umbriel::View::selectBestIconBuffer(&iconA, 16) == &entry32);
  CHECK(umbriel::View::selectBestIconBuffer(&iconA, 32) == &entry32);
  CHECK(umbriel::View::selectBestIconBuffer(&iconA, 33) == &entry48);
  CHECK(umbriel::View::selectBestIconBuffer(&iconA, 64) == &entry48);

  wl_list_remove(&entry32.link);
  wl_list_remove(&entry48.link);
  // Reverse insertion order: 32x32 @2 before 48x48 @1.
  wlr_xdg_toplevel_icon_v1 iconB{};
  wl_list_init(&iconB.buffers);
  wl_list_insert(&iconB.buffers, &entry48.link);
  wl_list_insert(&iconB.buffers, &entry32.link);

  const wlr_xdg_toplevel_icon_v1_buffer* bestB = umbriel::View::selectBestIconBuffer(&iconB);
  CHECK(bestB == &entry48);
  CHECK(umbriel::View::selectBestIconBuffer(&iconB, 32) == &entry32);
}

int main() { return RUN_TESTS(); }
