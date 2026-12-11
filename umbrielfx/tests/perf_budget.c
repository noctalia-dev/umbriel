// Compact budget tests for offscreen scratch pool eviction, persistent cache
// eviction, 8-bit quantized opacity setter dirty-checking, and batched node
// updates.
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
    // Three churn frames, each leasing more than the one before: each becomes
    // the working and peak set and moves the earlier ones out of both, so
    // those count toward the budget.
    for (int frame = 0; frame < 3; frame++) {
      for (int i = 0; i < 5; i++) {
        struct fx_framebuffer* scratch = fx_scratch_acquire(pool, 1024 + frame * 5 + i, 1024, DRM_FORMAT_XBGR8888);
        ok &= check(scratch != NULL, "size churn scratch allocated");
        fx_scratch_release(pool, scratch);
      }
      fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    }
    // Hold one lease across retirement: budget enforcement must never evict it.
    struct fx_framebuffer* leased = fx_scratch_acquire(pool, 1100, 1024, DRM_FORMAT_XBGR8888);
    ok &= check(leased != NULL, "active lease allocated");
    for (int i = 0; i < 3; i++) {
      fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    }
    uint64_t idle_bytes = 0;
    bool lease_present = false;
    int churn_left = 0;
    for (size_t i = 0; i < pool->scratch.count; i++) {
      const struct fx_scratch_entry* entry = &pool->scratch.entries[i];
      churn_left += entry->width >= 1024 && entry->width < 1024 + 15;
      lease_present |= entry->fb == leased && entry->in_use;
      if (!entry->in_use && !entry->working_set && !entry->peak_set) {
        idle_bytes += fx_framebuffer_bytes(entry->fb);
      }
    }
    ok &= check(churn_left < 15, "idle scratch outside the kept sets was evicted for the budget");
    ok &= check(idle_bytes <= FX_SCRATCH_IDLE_BUDGET_BYTES, "extended idle scratch stays within budget");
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
    for (int i = 2; i < FX_SCRATCH_IDLE_FRAME_LIMIT; i++) {
      float color[4] = {0.4f + i * 0.01f, 0.3f, 0.4f, 1.0f};
      wlr_scene_rect_set_color(bg, color);
      render_frame(fixture, scene_output, &rendered);
      ok &= check(rendered, "retirement frame rendered");
    }
  }

  ok &= check(
      fx_renderer_get_stats_for_test(fixture->renderer).live_scratch_bytes > 0,
      "the last working set outlives the scratch idle limit"
  );
  {
    struct wlr_egl_context previous;
    ok &= check(wlr_egl_make_current(fx_get_renderer(fixture->renderer)->egl, &previous), "working set context");
    struct fx_offscreen_buffers* pool = fx_offscreen_buffers_lookup(fixture->output);
    for (int i = FX_SCRATCH_IDLE_FRAME_LIMIT; i <= FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT; i++) {
      fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    }
    wlr_egl_restore_context(&previous);
  }
  struct fx_renderer_stats s_idle = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(s_idle.live_scratch_bytes == 0, "scratch pool evicted after the working set idle limit");

  wlr_scene_output_destroy(scene_output);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A blur chain on a large output (here 4096x2048 FP16: full, half and quarter
// size, 84 MiB) exceeds FX_SCRATCH_IDLE_BUDGET_BYTES on its own. An effect
// that pauses for longer than FX_SCRATCH_IDLE_FRAME_LIMIT frames, as blur does
// while the pointer moves over other parts of the output, must still reuse it.
static bool test_scratch_large_working_set(struct fixture* fixture) {
  struct wlr_egl_context previous;
  if (!check(wlr_egl_make_current(fx_get_renderer(fixture->renderer)->egl, &previous), "scratch context")) {
    return false;
  }
  struct fx_offscreen_buffers* pool = fx_offscreen_buffers_try_get(fixture->output);
  bool ok = check(pool != NULL, "offscreen buffers created");
  if (!ok) {
    wlr_egl_restore_context(&previous);
    return false;
  }
  pool->allocator = fixture->allocator;
  fx_renderer_reset_stats_for_test(fixture->renderer);

  static const int sizes[][2] = {{4096, 2048}, {2048, 1024}, {1024, 512}};
  const size_t chain_len = sizeof(sizes) / sizeof(sizes[0]);
  for (int cycle = 0; cycle < 4; cycle++) {
    struct fx_framebuffer* leased[3] = {0};
    for (size_t i = 0; i < chain_len; i++) {
      leased[i] = fx_scratch_acquire(pool, sizes[i][0], sizes[i][1], DRM_FORMAT_ABGR16161616F);
      ok &= check(leased[i] != NULL, "chain buffer leased");
    }
    for (size_t i = 0; i < chain_len; i++) {
      fx_scratch_release(pool, leased[i]);
    }
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    // Frames without the effect, longer than the scratch idle limit.
    for (int frame = 0; frame < 2 * FX_SCRATCH_IDLE_FRAME_LIMIT; frame++) {
      fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    }
  }
  struct fx_renderer_stats stats = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(stats.alloc_count == chain_len, "intermittent large chain reused its buffers");

  // The frame that leased the chain was its first idle frame.
  for (int idle = 2 * FX_SCRATCH_IDLE_FRAME_LIMIT + 1; idle < FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT; idle++) {
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  }
  ok &= check(pool->scratch.count == chain_len, "large chain kept up to the working set idle limit");
  fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  ok &= check(pool->scratch.count == 0, "large chain evicted after the working set idle limit");

  wlr_egl_restore_context(&previous);
  return ok;
}

// Scratch users alternate: the blur chain on some frames, another effect's
// smaller buffer on the frames between. A run of frames that lease only the
// other buffer, longer than FX_SCRATCH_IDLE_FRAME_LIMIT, must not cost the
// chain: the largest recent lease set stays alongside the latest one.
static bool test_scratch_alternating_users(struct fixture* fixture) {
  struct wlr_egl_context previous;
  if (!check(wlr_egl_make_current(fx_get_renderer(fixture->renderer)->egl, &previous), "scratch context")) {
    return false;
  }
  struct fx_offscreen_buffers* pool = fx_offscreen_buffers_try_get(fixture->output);
  bool ok = check(pool != NULL, "offscreen buffers created");
  if (!ok) {
    wlr_egl_restore_context(&previous);
    return false;
  }
  pool->allocator = fixture->allocator;
  fx_renderer_reset_stats_for_test(fixture->renderer);

  static const int sizes[][2] = {{4096, 2048}, {2048, 1024}, {1024, 512}};
  const size_t chain_len = sizeof(sizes) / sizeof(sizes[0]);
  for (int cycle = 0; cycle < 3; cycle++) {
    struct fx_framebuffer* leased[3] = {0};
    for (size_t i = 0; i < chain_len; i++) {
      leased[i] = fx_scratch_acquire(pool, sizes[i][0], sizes[i][1], DRM_FORMAT_ABGR16161616F);
      ok &= check(leased[i] != NULL, "chain buffer leased");
    }
    for (size_t i = 0; i < chain_len; i++) {
      fx_scratch_release(pool, leased[i]);
    }
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    for (int frame = 0; frame < 2 * FX_SCRATCH_IDLE_FRAME_LIMIT; frame++) {
      struct fx_framebuffer* other = fx_scratch_acquire(pool, 256, 256, DRM_FORMAT_ABGR8888);
      ok &= check(other != NULL, "other effect buffer leased");
      fx_scratch_release(pool, other);
      fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
    }
  }
  struct fx_renderer_stats stats = fx_renderer_get_stats_for_test(fixture->renderer);
  ok &= check(stats.alloc_count == chain_len + 1, "chain and other buffer allocated once each");

  for (int frame = 0; frame <= FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT; frame++) {
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  }
  ok &= check(pool->scratch.count == 0, "both sets evicted after the working set idle limit");

  wlr_egl_restore_context(&previous);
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

// Two copies of one scene: rects[0] covers the output, the others overlap it.
struct batch_scene {
  struct wlr_scene* scene;
  struct wlr_scene_output* output;
  struct wlr_scene_rect* rects[3];
};

static bool batch_scene_init(struct fixture* fixture, struct batch_scene* s) {
  *s = (struct batch_scene){0};
  s->scene = wlr_scene_create();
  if (s->scene == NULL) {
    return false;
  }
  s->output = wlr_scene_output_create(s->scene, fixture->output);
  const float opaque[4] = {0.2f, 0.4f, 0.6f, 1.0f};
  s->rects[0] = wlr_scene_rect_create(&s->scene->tree, TEST_WIDTH, TEST_HEIGHT, opaque);
  s->rects[1] = wlr_scene_rect_create(&s->scene->tree, 6, 6, opaque);
  s->rects[2] = wlr_scene_rect_create(&s->scene->tree, 4, 4, opaque);
  if (s->output == NULL || s->rects[0] == NULL || s->rects[1] == NULL || s->rects[2] == NULL) {
    return false;
  }
  wlr_scene_node_set_position(&s->rects[2]->node, 8, 8);
  pixman_region32_clear(&s->output->pending_commit_damage);
  return true;
}

// Moves one rect twice, resizes it between the moves, and hides the other.
static void batch_scene_change(struct batch_scene* s) {
  wlr_scene_node_set_position(&s->rects[1]->node, 5, 3);
  wlr_scene_rect_set_size(s->rects[1], 7, 9);
  wlr_scene_node_set_enabled(&s->rects[2]->node, false);
  wlr_scene_node_set_position(&s->rects[1]->node, 2, 4);
}

static void batch_scene_finish(struct batch_scene* s) {
  if (s->output != NULL) {
    wlr_scene_output_destroy(s->output);
  }
  if (s->scene != NULL) {
    wlr_scene_node_destroy(&s->scene->tree.node);
  }
}

static bool test_update_batch(struct fixture* fixture) {
  struct batch_scene separate, batched;
  bool ok = check(batch_scene_init(fixture, &separate), "separate scene created");
  ok &= check(batch_scene_init(fixture, &batched), "batched scene created");
  if (!ok) {
    batch_scene_finish(&separate);
    batch_scene_finish(&batched);
    return false;
  }

  batch_scene_change(&separate);

  umbrielfx_scene_begin_update_batch(batched.scene);
  umbrielfx_scene_begin_update_batch(batched.scene);
  batch_scene_change(&batched);
  umbrielfx_scene_end_update_batch(batched.scene);
  ok &= check(pixman_region32_empty(&batched.output->pending_commit_damage), "a nested batch end defers the damage");
  umbrielfx_scene_end_update_batch(batched.scene);

  for (size_t i = 0; i < 3; i++) {
    ok &= check(
        pixman_region32_equal(&separate.rects[i]->node.visible, &batched.rects[i]->node.visible),
        "a batch ends with the visibility separate updates reach"
    );
  }
  pixman_region32_t missed;
  pixman_region32_init(&missed);
  pixman_region32_subtract(&missed, &separate.output->pending_commit_damage, &batched.output->pending_commit_damage);
  ok &= check(
      pixman_region32_not_empty(&batched.output->pending_commit_damage) && pixman_region32_empty(&missed),
      "a batch damages everything separate updates do"
  );
  pixman_region32_fini(&missed);

  batch_scene_finish(&separate);
  batch_scene_finish(&batched);
  return ok;
}

static struct fx_framebuffer* live_blur_level_for_test(struct fx_offscreen_buffers* pool, int width, int height) {
  struct fx_framebuffer* fb = NULL;
  bool failed = false;
  fx_framebuffer_get_or_create_custom(
      pool->renderer, pool->allocator, width, height, DRM_FORMAT_XBGR8888, &fb, &failed
  );
  return failed ? NULL : fb;
}

static uint64_t idle_evictable_bytes(const struct fx_offscreen_buffers* pool) {
  uint64_t bytes = 0;
  for (size_t i = 0; i < pool->scratch.count; i++) {
    if (!pool->scratch.entries[i].in_use
        && !pool->scratch.entries[i].working_set
        && !pool->scratch.entries[i].peak_set) {
      bytes += fx_framebuffer_bytes(pool->scratch.entries[i].fb);
    }
  }
  return bytes;
}

// Ends a frame that leased only a small buffer, so earlier scratch leaves the working set.
static bool end_frame_with_small_lease(struct fx_offscreen_buffers* pool) {
  struct fx_framebuffer* current = fx_scratch_acquire(pool, 64, 64, DRM_FORMAT_XBGR8888);
  fx_scratch_release(pool, current);
  fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  return current != NULL;
}

// The kept live blur level ages like the scratch working set: a frame that used it holds it like a lease, it
// retires after the working set idle limit, and it is never evicted for the idle scratch budget.
static bool test_live_blur_level_budget(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float color[4] = {0.2f, 0.3f, 0.4f, 1.0f};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, color);
  wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  bool rendered = false;
  render_frame(fixture, scene_output, &rendered);
  bool ok = check(rendered, "blur frame rendered");
  struct wlr_egl_context previous;
  ok &= check(wlr_egl_make_current(fx_get_renderer(fixture->renderer)->egl, &previous), "level budget context");
  struct fx_offscreen_buffers* pool = fx_offscreen_buffers_lookup(fixture->output);
  ok &= check(pool != NULL, "offscreen buffers exist");
  if (!ok) {
    wlr_scene_output_destroy(scene_output);
    wlr_scene_node_destroy(&scene->tree.node);
    return false;
  }
  // Retire the blur frame's scratch, its working set, so only this test's buffers count.
  for (int i = 0; i <= FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT; i++) {
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  }
  ok &= check(pool->scratch.count == 0 && pool->live_blur_level == NULL, "pool starts empty");

  // An idle level is not evicted for the budget: idle scratch outside the working set pays instead.
  pool->live_blur_level = live_blur_level_for_test(pool, 2048, 1024);
  ok &= check(pool->live_blur_level != NULL, "level allocated");
  const uint64_t generation = pool->live_blur_generation;
  for (int i = 0; i < 9; i++) {
    struct fx_framebuffer* scratch = fx_scratch_acquire(pool, 1024, 1024 + i, DRM_FORMAT_XBGR8888);
    ok &= check(scratch != NULL, "scratch allocated");
    fx_scratch_release(pool, scratch);
  }
  fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  ok &= check(end_frame_with_small_lease(pool), "a later frame leases other scratch");
  for (int i = 0; i < 2; i++) {
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  }
  ok &= check(pool->live_blur_level != NULL, "idle level is not evicted for the budget");
  ok &= check(pool->live_blur_generation == generation, "the level keeps its generation");
  ok &= check(idle_evictable_bytes(pool) <= FX_SCRATCH_IDLE_BUDGET_BYTES, "idle scratch evicted to the budget");

  // A frame that used it holds it like a lease.
  for (int i = 0; i < FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT + 2; i++) {
    fx_offscreen_buffers_use_live_blur(pool);
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  }
  ok &= check(pool->live_blur_level != NULL, "used level is kept");

  // Unused, it retires after the working set idle limit, not after the scratch idle limit.
  for (int i = 0; i < FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT; i++) {
    fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  }
  ok &= check(pool->live_blur_level != NULL, "level kept through the working set idle limit");
  fx_scratch_end_frame(pool, FX_SCRATCH_IDLE_FRAME_LIMIT);
  ok &= check(pool->live_blur_level == NULL, "idle level retired after the working set idle limit");
  ok &= check(pool->live_blur_generation != generation, "retirement starts a new level generation");

  wlr_egl_restore_context(&previous);
  wlr_scene_output_destroy(scene_output);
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
  if (strcmp(argv[1], "scratch-pool-eviction") == 0) {
    ok = test_scratch_pool_eviction(&fixture);
  } else if (strcmp(argv[1], "scratch-large-working-set") == 0) {
    ok = test_scratch_large_working_set(&fixture);
  } else if (strcmp(argv[1], "scratch-alternating-users") == 0) {
    ok = test_scratch_alternating_users(&fixture);
  } else if (strcmp(argv[1], "live-blur-level-budget") == 0) {
    ok = test_live_blur_level_budget(&fixture);
  } else if (strcmp(argv[1], "persistent-cache-eviction") == 0) {
    ok = test_persistent_cache_eviction(&fixture);
  } else if (strcmp(argv[1], "update-batch") == 0) {
    ok = test_update_batch(&fixture);
  } else {
    fprintf(stderr, "unknown case: %s\n", argv[1]);
    ok = false;
  }

  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
