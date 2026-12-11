#include "render_fixture.h"

#include <time.h>
#include <wlr/render/pass.h>

// Upper bound both for the query result to arrive after the readback below
// waited for the GPU, and for the duration of a 16x16 rectangle pass.
#define TIMER_WAIT_NS 1000000000LL

static int64_t monotonic_ns(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

// A render timer reports a plausible duration once the GPU has finished the
// pass. Its availability, disjoint, and timestamp queries must reach the
// driver, or the timer never reports anything or reports garbage.
static bool test_duration_after_finish(struct fixture* fixture) {
  struct wlr_render_timer* timer = wlr_render_timer_create(fixture->renderer);
  if (!check(timer != NULL, "create render timer")) {
    return false;
  }

  struct wlr_buffer* buffer = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  bool ok = check(buffer != NULL, "allocate target");
  if (ok) {
    struct wlr_render_pass* pass =
        wlr_renderer_begin_buffer_pass(fixture->renderer, buffer, &(struct wlr_buffer_pass_options){.timer = timer});
    ok = check(pass != NULL, "begin pass");
    if (ok) {
      wlr_render_pass_add_rect(
          pass,
          &(struct wlr_render_rect_options){
              .box = {.width = TEST_WIDTH, .height = TEST_HEIGHT},
              .color = {.r = 1.0F, .g = 0.5F, .b = 0.25F, .a = 1.0F},
          }
      );
      ok = check(wlr_render_pass_submit(pass), "submit pass");
    }
  }

  // The readback waits for the pass, so the timestamp query is done or about
  // to be.
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  ok = ok && check(read_buffer(fixture, buffer, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels), "read back target");

  int duration = -1;
  if (ok) {
    const int64_t deadline = monotonic_ns() + TIMER_WAIT_NS;
    while ((duration = wlr_render_timer_get_duration_ns(timer)) < 0 && monotonic_ns() < deadline) {
      nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }
    ok = check(duration >= 0, "render timer reports a duration after the GPU finished")
        && check(duration < TIMER_WAIT_NS, "render timer duration is plausible");
  }

  if (buffer != NULL) {
    wlr_buffer_drop(buffer);
  }
  wlr_render_timer_destroy(timer);
  return ok;
}

int main(int argc, char* argv[]) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s CASE\n", argv[0]);
    return EXIT_FAILURE;
  }

  struct fixture fixture;
  if (!fixture_init(&fixture)) {
    fprintf(stderr, "SKIP: no FP16-capable DRM render node\n");
    fixture_finish(&fixture);
    return 77;
  }

  if (!fx_get_renderer(fixture.renderer)->exts.EXT_disjoint_timer_query) {
    fprintf(stderr, "SKIP: renderer has no EXT_disjoint_timer_query\n");
    fixture_finish(&fixture);
    return 77;
  }

  bool ok;
  if (strcmp(argv[1], "duration-after-finish") == 0) {
    ok = test_duration_after_finish(&fixture);
  } else {
    fprintf(stderr, "unknown case: %s\n", argv[1]);
    ok = false;
  }

  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
