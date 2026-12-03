// Compact budget tests for offscreen scratch pool eviction, persistent cache
// eviction, and 8-bit quantized opacity setter dirty-checking.
#include "render_fixture.h"

static void render_frame(struct fixture* fixture, struct wlr_scene_output* scene_output, bool* rendered_out) {
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  if (rendered_out != NULL) {
    *rendered_out = rendered != NULL;
  }
  if (rendered != NULL) {
    wlr_buffer_unlock(rendered);
  }
  pixman_region32_clear(&scene_output->pending_commit_damage);
  wlr_output_state_finish(&state);
}

static bool test_scratch_pool_eviction(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  if (!check(scene != NULL && scene_output != NULL, "scene and output created")) {
    if (scene != NULL) {
      wlr_scene_node_destroy(&scene->tree.node);
    }
    return false;
  }

  const float bg_color[4] = {0.2f, 0.3f, 0.4f, 1.0f};
  struct wlr_scene_rect* bg = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, bg_color);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_set_blur_data(scene, 2, 4, 0.0f, 1.0f, 1.0f, 1.0f);

  bool ok = check(bg != NULL && blur != NULL, "bg and blur created");
  fx_renderer_reset_stats_for_test(fixture->renderer);

  // Frame 1: active blur allocates scratch buffers.
  bool rendered = false;
  render_frame(fixture, scene_output, &rendered);
  struct fx_renderer_stats s1 = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(rendered, "frame 1 rendered");
  ok &= check(s1.live_scratch_bytes > 0, "scratch pool populated after blur frame");
  ok &= check(s1.alloc_count > 0, "frame 1 allocated scratch buffers");

  // Frame 2: second active blur reuses scratch pool without new allocations.
  const float bg_color2[4] = {0.25f, 0.3f, 0.4f, 1.0f};
  wlr_scene_rect_set_color(bg, bg_color2);
  render_frame(fixture, scene_output, &rendered);
  struct fx_renderer_stats s2 = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(rendered, "frame 2 rendered");
  ok &= check(s2.alloc_count == s1.alloc_count, "frame 2 reused scratch pool without allocating");
  ok &= check(s2.live_scratch_bytes > 0, "scratch pool still live after frame 2");

  {
    // A 30 Hz rebuild can be separated by four other frames at 144 Hz.
    wlr_scene_node_set_enabled(&blur->node, false);
    for (int i = 0; i < 4; i++) {
      float color[4] = {0.3f + i * 0.01f, 0.3f, 0.4f, 1.0f};
      wlr_scene_rect_set_color(bg, color);
      render_frame(fixture, scene_output, &rendered);
      ok &= check(rendered, "intervening frame rendered");
    }
    wlr_scene_node_set_enabled(&blur->node, true);
    render_frame(fixture, scene_output, &rendered);
    struct fx_renderer_stats reused = fx_renderer_get_stats_for_test(fixture->renderer);
    ok &= check(rendered, "intermittent blur rendered");
    ok &= check(reused.alloc_count == s2.alloc_count, "intermittent blur reused retained scratch");
    ok &= check(reused.live_scratch_bytes == s2.live_scratch_bytes, "retention did not grow scratch pool");
    struct wlr_egl_context previous;
    ok &= check(wlr_egl_make_current(fx_get_renderer(fixture->renderer)->egl, &previous), "scratch budget context");
    struct fx_offscreen_buffers* pool = fx_offscreen_buffers_lookup(fixture->output);
    for (int i = 0; i < 10; i++) {
      struct fx_framebuffer* scratch = fx_scratch_acquire(pool, 1024 + i, 1024, DRM_FORMAT_XBGR8888);
      ok &= check(scratch != NULL, "size churn scratch allocated");
      fx_scratch_release(pool, scratch);
    }
    // Hold one lease across retirement: budget enforcement must never evict it.
    struct fx_framebuffer* leased = fx_scratch_acquire(pool, 1100, 1024, DRM_FORMAT_XBGR8888);
    ok &= check(leased != NULL, "active lease allocated");
    for (int i = 0; i < 3; i++) {
      fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    }
    uint64_t idle_bytes = 0;
    bool lease_present = false;
    for (size_t i = 0; i < pool->scratch.count; i++) {
      const struct fx_scratch_entry* entry = &pool->scratch.entries[i];
      lease_present |= entry->fb == leased && entry->in_use;
      if (!entry->in_use) {
        idle_bytes += fx_framebuffer_bytes(entry->fb);
      }
    }
    ok &= check(idle_bytes <= 32 * 1024 * 1024, "extended idle scratch stays within budget");
    ok &= check(lease_present, "budget preserves active scratch leases");
    fx_scratch_release(pool, leased);
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    wlr_egl_restore_context(&previous);
  }

  // Disable blur and render 2 idle frames (with a tiny bg color change so passes execute).
  wlr_scene_node_set_enabled(&blur->node, false);
  const float bg_color3[4] = {0.3f, 0.3f, 0.4f, 1.0f};
  wlr_scene_rect_set_color(bg, bg_color3);
  render_frame(fixture, scene_output, &rendered);
  ok &= check(rendered, "idle frame 1 rendered");

  const float bg_color4[4] = {0.35f, 0.3f, 0.4f, 1.0f};
  wlr_scene_rect_set_color(bg, bg_color4);
  render_frame(fixture, scene_output, &rendered);
  ok &= check(rendered, "idle frame 2 rendered");

  {
    ok &= check(
        fx_renderer_get_stats_for_test(fixture->renderer).live_scratch_bytes > 0,
        "retained scratch survives two idle frames"
    );
    for (int i = 2; i < 8; i++) {
      float color[4] = {0.4f + i * 0.01f, 0.3f, 0.4f, 1.0f};
      wlr_scene_rect_set_color(bg, color);
      render_frame(fixture, scene_output, &rendered);
      ok &= check(rendered, "retirement frame rendered");
    }
  }

  struct fx_renderer_stats s_idle = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(s_idle.live_scratch_bytes == 0, "scratch pool evicted after configured idle frames");

  wlr_scene_output_destroy(scene_output);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_persistent_cache_eviction(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  if (!check(scene != NULL && scene_output != NULL, "scene and output created")) {
    if (scene != NULL) {
      wlr_scene_node_destroy(&scene->tree.node);
    }
    return false;
  }

  const float bg_color[4] = {0.2f, 0.4f, 0.6f, 1.0f};
  struct wlr_scene_rect* bg = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, bg_color);
  struct wlr_scene_optimized_blur* opt_blur = wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);
  wlr_scene_set_blur_data(scene, 2, 4, 0.0f, 1.0f, 1.0f, 1.0f);

  bool ok = check(bg != NULL && opt_blur != NULL && blur != NULL, "scene nodes created");
  fx_renderer_reset_stats_for_test(fixture->renderer);

  bool rendered = false;
  render_frame(fixture, scene_output, &rendered);
  struct fx_renderer_stats s1 = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(rendered, "active optimized blur frame rendered");
  ok &= check(s1.live_cache_bytes > 0, "persistent cache populated after optimized blur frame");

  // Disable optimized blur + blur and render 2 idle frames.
  wlr_scene_node_set_enabled(&blur->node, false);
  wlr_scene_node_set_enabled(&opt_blur->node, false);

  const float bg_color2[4] = {0.25f, 0.4f, 0.6f, 1.0f};
  wlr_scene_rect_set_color(bg, bg_color2);
  render_frame(fixture, scene_output, &rendered);
  ok &= check(rendered, "idle frame 1 rendered");

  const float bg_color3[4] = {0.3f, 0.4f, 0.6f, 1.0f};
  wlr_scene_rect_set_color(bg, bg_color3);
  render_frame(fixture, scene_output, &rendered);
  ok &= check(rendered, "idle frame 2 rendered");

  struct fx_renderer_stats s_idle = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(s_idle.live_cache_bytes == 0, "persistent cache evicted after 2 idle frames");

  wlr_scene_output_destroy(scene_output);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_blur_damage_accumulation(void) {
  struct wlr_scene* scene = wlr_scene_create();
  if (!check(scene != NULL, "damage test scene")) {
    return false;
  }
  struct wlr_scene_optimized_blur* blur = wlr_scene_optimized_blur_create(&scene->tree, 400, 300);
  bool ok = check(blur != NULL, "damage test marker");
  if (blur != NULL) {
    pixman_region32_t damage;
    pixman_region32_init_rect(&damage, 11, 17, 7, 9);
    wlr_scene_optimized_blur_mark_damage(blur, &damage);
    pixman_region32_translate(&damage, 200, 100);
    wlr_scene_optimized_blur_mark_damage(blur, &damage);
    ok &= check(blur->dirty && blur->partial_damage, "partial updates accumulate");
    ok &= check(
        pixman_region32_contains_point(&blur->damage, 12, 18, NULL)
            && pixman_region32_contains_point(&blur->damage, 212, 118, NULL),
        "both updates preserved"
    );
    ok &= check(!pixman_region32_contains_point(&blur->damage, 100, 100, NULL), "unaffected pixels excluded");
    wlr_scene_optimized_blur_mark_dirty(blur);
    wlr_scene_optimized_blur_mark_damage(blur, &damage);
    ok &= check(blur->dirty && !blur->partial_damage, "full invalidation dominates later partial updates");
    pixman_region32_fini(&damage);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

int main(int argc, char** argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s <case>\n", argv[0]);
    return EXIT_FAILURE;
  }

  struct fixture fixture;
  if (!fixture_init(&fixture)) {
    fixture_finish(&fixture);
    return 77;
  }

  (void)create_output_buffer;
  bool ok = false;
  if (strcmp(argv[1], "blur-damage-accumulation") == 0) {
    ok = test_blur_damage_accumulation();
  } else if (strcmp(argv[1], "scratch-pool-eviction") == 0) {
    ok = test_scratch_pool_eviction(&fixture);
  } else if (strcmp(argv[1], "persistent-cache-eviction") == 0) {
    ok = test_persistent_cache_eviction(&fixture);
  } else {
    fprintf(stderr, "unknown case: %s\n", argv[1]);
    ok = false;
  }

  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
