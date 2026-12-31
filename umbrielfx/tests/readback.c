#include "render/egl.h"
#include "render_fixture.h"

#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <wlr/interfaces/wlr_ext_image_capture_source_v1.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>

#define TARGET_WIDTH 64
#define TARGET_HEIGHT 48

// DMA_BUF_SYNC_START also waits for the buffer's write fences, such as the
// render fence a native pass attaches on submit.
static bool dmabuf_sync(int fd, uint64_t flags) {
  struct dma_buf_sync sync = {.flags = flags | DMA_BUF_SYNC_READ};
  return ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) == 0;
}

// Reads one ARGB8888 pixel straight from the DMA-BUF memory, bypassing EGL.
static bool read_mapped_pixel(struct wlr_buffer* buffer, int x, int y, uint32_t* out) {
  struct wlr_dmabuf_attributes dmabuf = {0};
  if (!check(wlr_buffer_get_dmabuf(buffer, &dmabuf), "target exports a DMA-BUF")) {
    return false;
  }
  const size_t size = dmabuf.offset[0] + (size_t)dmabuf.stride[0] * buffer->height;
  uint8_t* map = mmap(NULL, size, PROT_READ, MAP_SHARED, dmabuf.fd[0], 0);
  if (!check(map != MAP_FAILED, "target DMA-BUF maps")) {
    return false;
  }
  const bool synced = check(dmabuf_sync(dmabuf.fd[0], DMA_BUF_SYNC_START), "rendering into the DMA-BUF completes");
  if (synced) {
    memcpy(out, map + dmabuf.offset[0] + (size_t)y * dmabuf.stride[0] + (size_t)x * 4, sizeof(*out));
    dmabuf_sync(dmabuf.fd[0], DMA_BUF_SYNC_END);
  }
  munmap(map, size);
  return synced;
}

static bool expect_pixel(struct wlr_buffer* buffer, int x, int y, uint32_t expected) {
  uint32_t pixel = 0;
  if (!read_mapped_pixel(buffer, x, y, &pixel)) {
    return false;
  }
  if (pixel != expected) {
    fprintf(stderr, "FAIL: pixel (%d, %d) is 0x%08X, expected 0x%08X\n", x, y, pixel, expected);
    return false;
  }
  return true;
}

static bool expect_pixel_rgb(struct wlr_buffer* buffer, int x, int y, uint32_t expected) {
  uint32_t pixel = 0;
  if (!read_mapped_pixel(buffer, x, y, &pixel)) {
    return false;
  }
  if ((pixel & 0x00FFFFFFU) != expected) {
    fprintf(stderr, "FAIL: pixel (%d, %d) is 0x%08X, expected RGB 0x%06X\n", x, y, pixel, expected);
    return false;
  }
  return true;
}

static struct wlr_buffer* create_linear_buffer_format(struct fixture* fixture, uint32_t format) {
  struct wlr_drm_format_set linear = {0};
  wlr_drm_format_set_add(&linear, format, DRM_FORMAT_MOD_LINEAR);
  struct wlr_buffer* buffer = wlr_allocator_create_buffer(
      fixture->allocator, TARGET_WIDTH, TARGET_HEIGHT, wlr_drm_format_set_get(&linear, format)
  );
  wlr_drm_format_set_finish(&linear);
  return buffer;
}

static struct wlr_buffer* create_linear_buffer(struct fixture* fixture) {
  return create_linear_buffer_format(fixture, DRM_FORMAT_ARGB8888);
}

// Red, with a blue block in the top-left quarter of the top rows.
static bool render_pattern(struct fixture* fixture, struct wlr_buffer* buffer) {
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, buffer, NULL);
  if (!check(pass != NULL, "begin a pass on the LINEAR buffer")) {
    return false;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TARGET_WIDTH, .height = TARGET_HEIGHT},
          .color = {.r = 1.0F, .a = 1.0F},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TARGET_WIDTH / 2, .height = TARGET_HEIGHT / 4},
          .color = {.b = 1.0F, .a = 1.0F},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  return check(wlr_render_pass_submit(pass), "submit the pass");
}

static bool linear_is_render_format(struct fixture* fixture) {
  const struct wlr_drm_format_set* formats = fixture->renderer->impl->get_render_formats(fixture->renderer);
  return check(
      wlr_drm_format_set_has(formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR), "ARGB8888 LINEAR is a render format"
  );
}

// The cursor plane path: wlroots intersects the plane's LINEAR-only ARGB8888
// with the render formats and renders the cursor into that buffer.
static bool test_linear_target(struct fixture* fixture) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  if (!linear_is_render_format(fixture)) {
    return false;
  }

  struct wlr_buffer* buffer = create_linear_buffer(fixture);
  if (!check(buffer != NULL, "allocate an ARGB8888 LINEAR buffer")) {
    return false;
  }

  bool ok = render_pattern(fixture, buffer);

  struct fx_framebuffer* framebuffer = fx_framebuffer_get_or_create(renderer, buffer);
  const bool expect_readback = renderer->readback_formats.len > 0;
  ok = ok
      && check(
           framebuffer != NULL && framebuffer->readback == expect_readback, "readback only where EGL cannot render"
      );
  // Rows in memory run top to bottom, as the cursor plane scans them out.
  ok = ok && expect_pixel(buffer, 0, 0, 0xFF0000FF);
  ok = ok && expect_pixel(buffer, TARGET_WIDTH / 2 - 1, TARGET_HEIGHT / 4 - 1, 0xFF0000FF);
  ok = ok && expect_pixel(buffer, TARGET_WIDTH / 2, 0, 0xFFFF0000);
  ok = ok && expect_pixel(buffer, TARGET_WIDTH - 1, TARGET_HEIGHT - 1, 0xFFFF0000);

  wlr_buffer_drop(buffer);
  return ok;
}

static bool test_linear_xrgb_target(struct fixture* fixture) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  const struct wlr_drm_format_set* formats = fixture->renderer->impl->get_render_formats(fixture->renderer);
  if (!wlr_drm_format_set_has(formats, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR)) {
    fprintf(stderr, "SKIP: XRGB8888 LINEAR is not a render format on this device\n");
    return true;
  }

  struct wlr_buffer* buffer = create_linear_buffer_format(fixture, DRM_FORMAT_XRGB8888);
  if (!check(buffer != NULL, "allocate an XRGB8888 LINEAR buffer")) {
    return false;
  }

  bool ok = render_pattern(fixture, buffer);

  struct fx_framebuffer* framebuffer = fx_framebuffer_get_or_create(renderer, buffer);
  const bool expect_readback =
      wlr_drm_format_set_has(&renderer->readback_formats, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR);
  ok = ok
      && check(
           framebuffer != NULL && framebuffer->readback == expect_readback,
           "XRGB8888 LINEAR readback only where EGL cannot render"
      );
  // Alpha is not part of XRGB8888; compare RGB bytes only.
  ok = ok && expect_pixel_rgb(buffer, 0, 0, 0x0000FF);
  ok = ok && expect_pixel_rgb(buffer, TARGET_WIDTH / 2, 0, 0xFF0000);
  wlr_buffer_drop(buffer);
  return ok;
}

static const struct wlr_ext_image_capture_source_v1_interface capture_source_impl = {0};

// Cursor capture sessions take their shared-memory format from the cursor
// swapchain: wlroots asks a texture of one of its buffers for the preferred
// read format and offers wl_shm only when there is one. The copy into the
// client's wl_shm buffer then reads the texture's pixels.
static bool test_linear_shm_capture(struct fixture* fixture) {
  if (!linear_is_render_format(fixture)) {
    return false;
  }

  struct wlr_drm_format_set linear = {0};
  wlr_drm_format_set_add(&linear, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(
      fixture->allocator, TARGET_WIDTH, TARGET_HEIGHT, wlr_drm_format_set_get(&linear, DRM_FORMAT_ARGB8888)
  );
  wlr_drm_format_set_finish(&linear);
  if (!check(swapchain != NULL, "create an ARGB8888 LINEAR swapchain")) {
    return false;
  }

  struct wlr_ext_image_capture_source_v1 source;
  wlr_ext_image_capture_source_v1_init(&source, &capture_source_impl);
  bool ok = check(
      wlr_ext_image_capture_source_v1_set_constraints_from_swapchain(&source, swapchain, fixture->renderer),
      "set capture constraints"
  );
  ok = ok
      && check(
           source.shm_formats_len == 1 && source.shm_formats[0] != DRM_FORMAT_INVALID,
           "the capture source offers a shared-memory format"
      );
  const uint32_t shm_format = ok ? source.shm_formats[0] : DRM_FORMAT_INVALID;
  wlr_ext_image_capture_source_v1_finish(&source);
  wlr_swapchain_destroy(swapchain);
  if (!ok) {
    return false;
  }

  struct wlr_buffer* buffer = create_linear_buffer(fixture);
  if (!check(buffer != NULL, "allocate an ARGB8888 LINEAR buffer")) {
    return false;
  }
  ok = render_pattern(fixture, buffer);

  uint32_t pixels[TARGET_WIDTH * TARGET_HEIGHT] = {0};
  ok = ok
      && check(
           shm_format == DRM_FORMAT_ARGB8888 || shm_format == DRM_FORMAT_ABGR8888,
           "the offered format is 8-bit with alpha"
      );
  ok = ok
      && check(
           read_buffer(fixture, buffer, DRM_FORMAT_ARGB8888, TARGET_WIDTH * sizeof(pixels[0]), pixels),
           "read the LINEAR buffer back as ARGB8888"
      );
  const struct {
    int x, y;
    uint32_t expected;
  } probes[] = {
      {0, 0, 0xFF0000FF},
      {TARGET_WIDTH / 2 - 1, TARGET_HEIGHT / 4 - 1, 0xFF0000FF},
      {TARGET_WIDTH / 2, 0, 0xFFFF0000},
      {TARGET_WIDTH - 1, TARGET_HEIGHT - 1, 0xFFFF0000},
  };
  for (size_t i = 0; ok && i < sizeof(probes) / sizeof(probes[0]); i++) {
    const uint32_t pixel = pixels[probes[i].y * TARGET_WIDTH + probes[i].x];
    if (pixel != probes[i].expected) {
      fprintf(
          stderr, "FAIL: read pixel (%d, %d) is 0x%08X, expected 0x%08X\n", probes[i].x, probes[i].y, pixel,
          probes[i].expected
      );
      ok = false;
    }
  }

  wlr_buffer_drop(buffer);
  return ok;
}

// Swapchains and capture buffers allocate from the whole modifier list. They
// must keep a natively renderable layout and never fall onto the copy path.
static bool test_full_format_avoids_readback(struct fixture* fixture) {
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  if (renderer->readback_formats.len == 0) {
    fprintf(stderr, "SKIP: EGL renders every ARGB8888 layout on this device\n");
    return true;
  }

  struct wlr_buffer* buffer = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TARGET_WIDTH, TARGET_HEIGHT);
  if (!check(buffer != NULL, "allocate from the full ARGB8888 render format")) {
    return false;
  }
  struct fx_framebuffer* framebuffer = fx_framebuffer_get_or_create(renderer, buffer);
  bool ok = check(framebuffer != NULL && !framebuffer->readback, "full-format buffer renders natively");
  wlr_buffer_drop(buffer);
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

  bool ok;
  if (strcmp(argv[1], "linear-target") == 0) {
    ok = test_linear_target(&fixture);
  } else if (strcmp(argv[1], "linear-xrgb-target") == 0) {
    ok = test_linear_xrgb_target(&fixture);
  } else if (strcmp(argv[1], "linear-shm-capture") == 0) {
    ok = test_linear_shm_capture(&fixture);
  } else if (strcmp(argv[1], "full-format-avoids-readback") == 0) {
    ok = test_full_format_avoids_readback(&fixture);
  } else {
    fprintf(stderr, "unknown case: %s\n", argv[1]);
    ok = false;
  }

  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
