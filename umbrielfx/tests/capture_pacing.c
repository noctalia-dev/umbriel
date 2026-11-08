// Exercise the real scene-surface listeners with two scenes sharing a surface.
// No renderer or running desktop is required.
#undef NDEBUG
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>

static int failures;
#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      fprintf(stderr, "%d: %s\n", __LINE__, #condition);                                                               \
      failures++;                                                                                                      \
    }                                                                                                                  \
  } while (0)

static void update(struct wlr_scene_surface* surface, struct wlr_scene_output* output) {
  struct wlr_scene_outputs_update_event event = {.active = &output, .size = output ? 1 : 0};
  wl_signal_emit_mutable(&surface->buffer->events.outputs_update, &event);
}

static struct wlr_surface_output* membership(struct wlr_surface* surface, struct wlr_output* output) {
  struct wlr_surface_output* item;
  wl_list_for_each(item, &surface->current_outputs, link) {
    if (item->output == output) {
      return item;
    }
  }
  return NULL;
}

static int callbacks;
static void callback_destroy(struct wl_resource* resource) {
  wl_list_remove(wl_resource_get_link(resource));
  callbacks++;
}

static void request_frame(struct wlr_surface* surface, struct wl_client* client) {
  struct wl_resource* callback = wl_resource_create(client, &wl_callback_interface, 1, 0);
  assert(callback);
  wl_resource_set_implementation(callback, NULL, NULL, callback_destroy);
  wl_list_insert(&surface->current.frame_callback_list, wl_resource_get_link(callback));
}

static int scene_updates, scene_inputs;
static void count_scene_update(struct wl_listener* listener, void* data) {
  (void)listener;
  (void)data;
  scene_updates++;
}
static void count_scene_input(struct wl_listener* listener, void* data) {
  (void)listener;
  (void)data;
  scene_inputs++;
}

static void commit(struct wlr_surface* surface, uint32_t committed) {
  surface->current.committed = committed;
  wl_signal_emit_mutable(&surface->events.commit, NULL);
}

static void frame(struct wlr_scene_surface* surface, struct wlr_scene_output* output) {
  struct wlr_scene_frame_done_event event = {.output = output, .when = {1, 0}};
  wl_signal_emit_mutable(&surface->buffer->events.frame_done, &event);
}

int main(void) {
  struct wl_display* display = wl_display_create();
  assert(display);
  int sockets[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
  struct wl_client* client = wl_client_create(display, sockets[0]);
  assert(client);
  struct wlr_backend* backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
  assert(backend);
  struct wlr_output* monitor = wlr_headless_add_output(backend, 800, 600);
  struct wlr_output* capture = wlr_headless_add_output(backend, 800, 600);
  assert(monitor && capture);
  monitor->refresh = 60000;
  capture->refresh = 0;
  struct wlr_scene *desktop = wlr_scene_create(), *mirror = wlr_scene_create();
  assert(desktop && mirror);
  struct wlr_scene_output* desktop_output = wlr_scene_output_create(desktop, monitor);
  struct wlr_scene_output* capture_output = wlr_scene_output_create(mirror, capture);
  assert(desktop_output && capture_output);
  // Hand-built surface: only the fields the scene-surface listeners and
  // wlr_surface_send_enter/leave touch. A wlroots bump can add more.
  struct wlr_surface surface = {0};
  surface.resource = wl_resource_create(client, &wl_surface_interface, 1, 0);
  assert(surface.resource);
  wl_list_init(&surface.current_outputs);
  wl_list_init(&surface.current.frame_callback_list);
  wl_signal_init(&surface.events.destroy);
  wl_signal_init(&surface.events.commit);
  wlr_addon_set_init(&surface.addons);
  pixman_region32_init(&surface.opaque_region);
  struct wlr_scene_surface* real = wlr_scene_surface_create(&desktop->tree, &surface);
  struct wlr_scene_surface* copy = wlr_scene_surface_create(&mirror->tree, &surface);
  assert(real && copy);
  update(real, desktop_output);
  CHECK(membership(&surface, monitor) != NULL);
  // Starting capture must preserve membership and frame pacing on the monitor.
  update(copy, capture_output);
  CHECK(membership(&surface, monitor) != NULL);
  CHECK(membership(&surface, capture) != NULL);
  request_frame(&surface, client);
  frame(real, desktop_output);
  CHECK(callbacks == 1);
  update(real, desktop_output);
  CHECK(membership(&surface, capture) != NULL);
  // Stopping capture must not prevent the next desktop frame callback.
  update(copy, NULL);
  struct wlr_surface_output* capture_member = membership(&surface, capture);
  CHECK(capture_member != NULL && capture_member->suspended);
  frame(real, desktop_output);
  CHECK(callbacks == 1);
  request_frame(&surface, client);
  frame(real, desktop_output);
  CHECK(callbacks == 2);
  // A hidden window can be paced by capture; once capture stops, neither output
  // may deliver callbacks until the desktop or capture scene is active again.
  update(real, NULL);
  update(copy, capture_output);
  request_frame(&surface, client);
  frame(real, desktop_output);
  CHECK(callbacks == 2);
  frame(copy, capture_output);
  CHECK(callbacks == 3);
  update(copy, NULL);
  request_frame(&surface, client);
  frame(copy, capture_output);
  CHECK(callbacks == 3);
  update(real, desktop_output);
  frame(real, desktop_output);
  CHECK(callbacks == 4);
  // Plane-cursor damage must arrive unchanged on an untransformed output.
  pixman_region32_clear(&capture_output->pending_commit_damage);
  // The output may need to move the hardware plane without redrawing the scene. A gamma
  // change or a capture which needs the cursor pixels must still force a redraw.
  capture->needs_frame = true;
  capture_output->gamma_lut_changed = false;
  CHECK(wlr_scene_output_needs_frame(capture_output));
  CHECK(!wlr_scene_output_needs_redraw(capture_output));
  capture_output->gamma_lut_changed = true;
  CHECK(wlr_scene_output_needs_redraw(capture_output));
  capture_output->gamma_lut_changed = false;
  struct wlr_box cursor_box = {.x = 40, .y = 30, .width = 24, .height = 24};
  wlr_scene_output_damage_box(capture_output, &cursor_box);
  CHECK(wlr_scene_output_needs_redraw(capture_output));
  pixman_box32_t* extents = pixman_region32_extents(&capture_output->pending_commit_damage);
  CHECK(extents->x1 == 40 && extents->y1 == 30 && extents->x2 == 64 && extents->y2 == 54);
  // Transformed output: same box must still produce a deliverable frame.
  capture->transform = WL_OUTPUT_TRANSFORM_90;
  pixman_region32_clear(&capture_output->pending_commit_damage);
  wlr_scene_output_damage_box(capture_output, &cursor_box);
  CHECK(!pixman_region32_empty(&capture_output->pending_commit_damage));
  extents = pixman_region32_extents(&capture_output->pending_commit_damage);
  CHECK((extents->x2 - extents->x1) * (extents->y2 - extents->y1) == 24 * 24);
  capture->transform = WL_OUTPUT_TRANSFORM_NORMAL;
  // A sampling-policy change must damage the scene's own outputs: a capture
  // source renders only when its scene output has damage, so a live mirror
  // would otherwise keep the old method until the client's next frame.
  pixman_region32_clear(&capture_output->pending_commit_damage);
  pixman_region32_clear(&desktop_output->pending_commit_damage);
  wlr_scene_set_downsample_mode(mirror, WLR_SCENE_DOWNSAMPLE_BOX);
  CHECK(!pixman_region32_empty(&capture_output->pending_commit_damage));
  CHECK(pixman_region32_empty(&desktop_output->pending_commit_damage));
  // Setting the mode the scene already holds changes nothing, so it must not
  // ask for a repaint.
  pixman_region32_clear(&capture_output->pending_commit_damage);
  wlr_scene_set_downsample_mode(mirror, WLR_SCENE_DOWNSAMPLE_BOX);
  CHECK(pixman_region32_empty(&capture_output->pending_commit_damage));

  // The input region decides what the pointer hits without changing a pixel:
  // a commit that changes only it reaches input listeners, but no update
  // listener and no damage, not even where capture exclusion repaints the
  // whole output on every visual update.
  struct wl_listener scene_update = {.notify = count_scene_update};
  struct wl_listener scene_input = {.notify = count_scene_input};
  CHECK(wlr_scene_node_add_update_listener(&desktop->tree.node, &scene_update));
  CHECK(wlr_scene_node_add_input_listener(&desktop->tree.node, &scene_input));
  desktop_output->capture_exclusion_active = true;
  pixman_region32_clear(&desktop_output->pending_commit_damage);
  commit(&surface, 0);
  CHECK(scene_updates == 0 && scene_inputs == 0);
  commit(&surface, WLR_SURFACE_STATE_INPUT_REGION);
  CHECK(scene_inputs == 1);
  CHECK(scene_updates == 0);
  CHECK(pixman_region32_empty(&desktop_output->pending_commit_damage));
  desktop_output->capture_exclusion_active = false;
  wl_list_remove(&scene_input.link);
  wl_list_remove(&scene_update.link);

  wl_signal_emit_mutable(&surface.events.destroy, &surface);
  wlr_scene_node_destroy(&desktop->tree.node);
  wlr_scene_node_destroy(&mirror->tree.node);
  wlr_backend_destroy(backend);
  pixman_region32_fini(&surface.opaque_region);
  wlr_addon_set_finish(&surface.addons);
  wl_display_destroy_clients(display);
  wl_display_destroy(display);
  close(sockets[1]);
  return failures ? 1 : 0;
}
