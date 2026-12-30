// Exercise a single material over a live, striped backdrop without a shell client.
#include "render_fixture.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/scene/clip.h"

#include <math.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

enum { W = 640, H = 400 };
static uint8_t pixels[H][W][4], reference[H][W][4];

static bool draw(struct fixture* f, struct wlr_scene_output* out, struct wlr_swapchain* chain, bool tick) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  struct wlr_scene_timer timer = {0};
  struct wlr_scene_output_state_options options = {.swapchain = chain, .timer = &timer};
  bool ok = wlr_scene_output_build_state(out, &state, &options) && state.buffer != NULL;
  if (ok) {
    scene_output_acknowledge_damage(out, &state);
    ok = read_buffer(f, state.buffer, DRM_FORMAT_ARGB8888, W * 4, pixels);
    const pixman_box32_t* box = pixman_region32_extents(&state.damage);
    if (tick) {
      ok &= check(
          pixman_region32_contains_point(&state.damage, W / 2, 10, NULL)
              && box->x1 > 0
              && box->x2 < W
              && box->y2 < H / 2,
          "clock damage stays local"
      );
    }
    if (timer.render_timer) {
      int ns = wlr_render_timer_get_duration_ns(timer.render_timer);
      if (ns >= 0) {
        fprintf(
            stderr, "%s: damage bounds %dx%d, GPU %d ns\n", tick ? "clock" : "scene", box->x2 - box->x1,
            box->y2 - box->y1, ns
        );
      }
    }
  }
  wlr_scene_timer_finish(&timer);
  wlr_output_state_finish(&state);
  return ok;
}

static bool shape(struct wlr_scene_blur* blur, float scale, float depth, float frame) {
  float bar = 33 * scale, radius = 12 * scale, reach = 9 * scale;
  const struct fx_shell_material material = {
      .width = W,
      .height = bar,
      .frame = frame,
      .corners = {0, 0, -radius, -radius},
      .panel_start = W / 4,
      .panel_end = W * 3 / 4,
      .panel_radius = radius,
      .depth = depth,
      .tint = {0.13f, 0.09f, 0.25f, 0.65f},
      .border = {0.9f, 0.8f, 1, 0.4f},
      .border_width = 1,
      .shadow_color = {0, 1, 0},
      .shadow_softness = reach,
      .shadow_alpha = 0.45f,
      .shadow_y = 2 * scale,
      .blur = true,
  };
  wlr_scene_blur_set_shell_material(blur, &material);
  const int pad = ceilf(radius + reach + 2 * scale + 1);
  int edge = ceilf(frame) + pad;
  pixman_region32_t clip;
  pixman_region32_init_rect(&clip, 0, 0, W, ceilf(bar) + pad);
  if (frame > 0) {
    pixman_region32_union_rect(&clip, &clip, 0, 0, edge, H);
    pixman_region32_union_rect(&clip, &clip, W - edge, 0, edge, H);
    pixman_region32_union_rect(&clip, &clip, 0, H - edge, W, edge);
  }
  pixman_region32_union_rect(&clip, &clip, W / 4 - pad, 0, W / 2 + 2 * pad, ceilf(bar + depth) + pad);
  bool ok = wlr_scene_node_set_clip_region(&blur->node, &clip);
  pixman_region32_fini(&clip);
  return ok;
}

// A frame strip meets a bar spanning two tiles. The reveal changes only the second tile.
static struct fx_shell_tile tile(struct fixture* f, int left, bool reveal) {
  uint8_t mask[96][128][4];
  for (int x = 0; x < 128; ++x) {
    int px = x + left;
    int bottom = px >= 228 && px < 292 ? (reveal && px >= 268 ? 80 : 40) : 8;
    for (int y = 0; y < 96; ++y) {
      mask[y][x][0] = y < bottom ? 255 : 0;
      mask[y][x][1] = y >= bottom - 2 && y < bottom ? 255 : 0;
      mask[y][x][2] = y < bottom ? 255 : y == bottom ? 128 : 0;
      mask[y][x][3] = 255;
    }
  }
  return (struct fx_shell_tile){
      .box = {left, 0, 128, 96},
      .texture = wlr_texture_from_pixels(f->renderer, DRM_FORMAT_ABGR8888, sizeof(mask[0]), 128, 96, mask),
  };
}

static bool draw_rotated(struct fixture* f, struct wlr_scene_output* out, struct wlr_swapchain* chain) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_scale(&state, 1.25f);
  wlr_output_state_set_transform(&state, WL_OUTPUT_TRANSFORM_90);
  wlr_damage_ring_add_whole(&out->damage_ring);
  struct wlr_scene_output_state_options options = {.swapchain = chain};
  bool ok = wlr_scene_output_build_state(out, &state, &options)
      && state.buffer
      && read_buffer(f, state.buffer, DRM_FORMAT_ARGB8888, W * 4, pixels);
  wlr_output_state_finish(&state);
  return ok;
}

static bool tiled(
    struct fixture* f, struct wlr_scene_output* out, struct wlr_swapchain* chain, struct wlr_scene_blur* blur,
    struct wlr_scene_rect* window
) {
  const struct fx_shell_tile closed[] = {tile(f, 132, false), tile(f, 260, false)};
  const struct fx_shell_tile open[] = {closed[0], tile(f, 260, true)};
  bool ok = check(closed[0].texture && closed[1].texture && open[1].texture, "upload shell tiles");
  struct fx_shell_material m = {
      .edge = 3,
      .tint = {1, 0, 0, 0.5f},
      .border = {0, 1, 0, 1},
      .shadow_color = {0, 0, 1},
      .shadow_alpha = 0.5f,
      .detached = true,
      .tiles = closed,
      .tile_count = 2,
  };
  pixman_region32_t clip;
  pixman_region32_init_rect(&clip, 140, 0, 240, 9);
  pixman_region32_union_rect(&clip, &clip, 228, 0, 64, 81);
  ok &= wlr_scene_node_set_clip_region(&blur->node, &clip);
  pixman_region32_fini(&clip);
  for (int live = 0; ok && live < 2; ++live) {
    m.blur = live;
    wlr_scene_blur_set_shell_material(blur, &m);
    scene_output_damage_whole(out);
    ok &= draw(f, out, chain, false);
    for (int x = 259; x <= 260; ++x) {
      const uint8_t* p = pixels[8][x];
      ok &= check(!memcmp(p, pixels[7][x], 4), "no interior stroke at the frame join");
      if (live) {
        ok &= check(p[0] > 0 && p[2] > p[0], "live backdrop crosses the tile edge");
      } else {
        ok &= check(p[2] >= 127 && p[2] <= 128 && !p[0] && !p[1], "one tint on either side of tile edge");
      }
      const uint8_t* border = pixels[39][x];
      const uint8_t* shadow = pixels[40][x];
      ok &= check(!border[0] && border[1] == 255 && !border[2], "single exterior stroke");
      ok &= check(shadow[0] == 64 && !shadow[1] && !shadow[2] && !pixels[41][x][0], "one colored shadow fringe");
    }
    ok &= check(!pixels[6][132][1] && pixels[6][144][1] == 255, "mask respects the pass clip");
  }

  if (ok) {
    int before = pixels[24][260][0];
    wlr_scene_node_set_position(&window->node, 236, 0);
    ok &= draw(f, out, chain, false);
    ok &= check(pixels[24][260][0] > before, "cached mask keeps the moving backdrop live");
    wlr_scene_node_set_position(&window->node, W / 4 + 24, 0);
    ok &= draw(f, out, chain, false);

    m.tiles = open;
    wlr_scene_blur_set_shell_material(blur, &m);
    pixman_region32_t damage;
    pixman_region32_init_rect(&damage, 268, 38, 24, 43);
    scene_output_damage(out, &damage);
    pixman_region32_fini(&damage);
    ok &=
        check(!pixman_region32_contains_point(&out->pending_commit_damage, 144, 6, NULL), "distant frame stays clean");
    ok &= draw(f, out, chain, false);
    ok &= check(pixels[39][272][1] < 255 && pixels[79][272][1] == 255, "replacement moves the exposed stroke");
    memcpy(reference, pixels, sizeof(pixels));
    wlr_damage_ring_add_whole(&out->damage_ring);
    ok &= draw(f, out, chain, false);
    ok &= check(!memcmp(reference, pixels, sizeof(pixels)), "incremental mask reveal matches full repaint");

    wlr_scene_blur_set_size(blur, 320, 512);
    ok &= draw_rotated(f, out, chain);
    struct wlr_box probe = {288, 79, 1, 1};
    wlr_box_transform(&probe, &probe, WL_OUTPUT_TRANSFORM_270, H, W);
    const uint8_t* p = pixels[probe.y][probe.x];
    ok &= check(!p[0] && p[1] == 255 && !p[2], "rotated stroke lands on its physical row without double scaling");

    m.blur = false;
    wlr_scene_blur_set_shell_material(blur, &m);
    ok &= draw_rotated(f, out, chain);
    memcpy(reference, pixels, sizeof(pixels));
    // Logical x 225 lies inside physical pixel 281, where both clips would round outward.
    struct wlr_scene_blur* sibling = wlr_scene_blur_create(blur->node.parent, 320, 512);
    wlr_scene_blur_set_shell_material(sibling, &m);
    pixman_region32_t left, right;
    pixman_region32_init(&left);
    pixman_region32_init(&right);
    pixman_region32_intersect_rect(&left, wlr_scene_node_get_clip_region(&blur->node), 0, 0, 225, 512);
    pixman_region32_subtract(&right, wlr_scene_node_get_clip_region(&blur->node), &left);
    ok &= wlr_scene_node_set_clip_region(&blur->node, &left);
    ok &= wlr_scene_node_set_clip_region(&sibling->node, &right);
    pixman_region32_fini(&left);
    pixman_region32_fini(&right);
    ok &= draw_rotated(f, out, chain);
    ok &= check(!memcmp(reference, pixels, sizeof(pixels)), "siblings paint their shared outline once");
    wlr_scene_node_destroy(&sibling->node);
    wlr_scene_blur_set_size(blur, W, H);
  }

  wlr_scene_node_set_enabled(&blur->node, false);
  wlr_scene_blur_set_shell_material(blur, NULL);
  wlr_texture_destroy(closed[0].texture);
  wlr_texture_destroy(closed[1].texture);
  wlr_texture_destroy(open[1].texture);
  scene_output_damage_whole(out);
  ok &= draw(f, out, chain, false);
  ok &= check(!pixels[24][260][2] && !pixels[79][272][1], "removing tiles restores sharp stripes");
  wlr_scene_node_set_enabled(&blur->node, true);
  return ok;
}

static bool run(struct fixture* f, bool preview) {
  struct wlr_output* output = wlr_headless_add_output(f->backend, W, H);
  if (!output || !wlr_output_init_render(output, f->allocator, f->renderer)) {
    return false;
  }
  bool ok = true;
  struct wlr_swapchain* chain = wlr_swapchain_create(f->allocator, W, H, get_render_format(f, DRM_FORMAT_ARGB8888));
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* out = wlr_scene_output_create(scene, output);
  wlr_scene_set_blur_data(scene, 2, 3, 0, 0.9f, 1.25f, 1.1f);
  const float white[] = {1, 1, 1, 1}, black[] = {0, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, W, H, white);
  for (int x = 0; x < W; x += 16) {
    struct wlr_scene_rect* stripe = wlr_scene_rect_create(&scene->tree, 8, H, black);
    wlr_scene_node_set_position(&stripe->node, x, 0);
  }
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 48, 80, white);
  wlr_scene_node_set_position(&window->node, W / 4 + 24, 0);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, W, H);
  struct wlr_scene_rect* clock = wlr_scene_rect_create(&scene->tree, 1, 1, white);
  wlr_scene_node_set_position(&clock->node, W / 2, 10);
  const float scales[] = {1, 1.25f, 1.5f, 2};
  for (size_t i = 0; ok && i < 4; i++) {
    float s = scales[i];
    int join = 33 * s;
    const float depths[] = {0, 5 * s, 90 * s, 5 * s, 0};
    for (size_t j = 0; ok && j < 5; j++) {
      ok &= shape(blur, s, depths[j], i ? 6 * s : 0);
      if (j == 0) {
        scene_output_damage_whole(out);
      } else {
        int pad = ceilf(23 * s + 1);
        int bottom = ceilf(33 * s + fmaxf(depths[j - 1], depths[j])) + pad;
        pixman_region32_t changed;
        pixman_region32_init_rect(&changed, W / 4 - pad, join - pad, W / 2 + 2 * pad, bottom - join + pad);
        scene_output_damage(out, &changed);
        pixman_region32_fini(&changed);
        ok &= check(
            !pixman_region32_contains_point(&out->pending_commit_damage, 0, H - 1, NULL),
            "reveal leaves distant frame corner clean"
        );
      }
      ok &= draw(f, out, chain, false);
      if (!ok) {
        break;
      }
      memcpy(reference, pixels, sizeof(pixels));
      wlr_damage_ring_add_whole(&out->damage_ring);
      ok &= draw(f, out, chain, false);
      ok &= check(!memcmp(reference, pixels, sizeof(pixels)), "incremental reveal matches full repaint");
      ok &= check(pixels[H - 80][W / 2 + 12][0] == 255, "frame leaves center untouched");
      if (j != 2) {
        continue;
      }
      for (int y = join - 3; y < join + 4; y++) {
        ok &= check(!memcmp(pixels[y][W / 2], pixels[join + 10][W / 2], 4), "no tint or shadow at join");
      }
      ok &= check(
          pixels[join][W / 2][0] > 0 && pixels[join][W / 2 + 12][0] < 200, "shared material covers both stripe colors"
      );
      ok &= check(pixels[join + 12][W / 2][0] > 42, "live blur samples neighboring white stripe");
      const uint8_t* fringe = pixels[(int)ceilf(123 * s) + 2][W / 2];
      ok &= check(fringe[1] > 0 && fringe[0] == 0 && fringe[2] == 0, "live compound casts a colored shadow");
      ok &= check(i ? pixels[H / 2][2][0] > 0 : pixels[H / 2][2][0] == 0, "optional side frame");
      if (preview && i == 1) {
        printf("P6\n%d %d\n255\n", W, H);
        for (int y = 0; y < H; y++) {
          for (int x = 0; x < W; x++) {
            for (int c = 2; c >= 0; c--) {
              putchar(pixels[y][x][c]);
            }
          }
        }
      }
      wlr_scene_node_set_position(&window->node, W / 2 - 24, 0);
      ok &= draw(f, out, chain, false);
      ok &= check(pixels[join][W / 2][0] > reference[join][W / 2][0], "moving window updates live backdrop");
      wlr_scene_node_set_position(&window->node, W / 4 + 24, 0);
      ok &= draw(f, out, chain, false);
      ok &= check(!memcmp(reference, pixels, sizeof(pixels)), "window round trip restores blur");
      wlr_scene_rect_set_color(clock, black);
      ok &= draw(f, out, chain, true);
      ok &= check(pixels[10][W / 2][0] == 0, "foreground changes above blur");
      wlr_scene_rect_set_color(clock, white);
      ok &= draw(f, out, chain, true);
      ok &= check(!memcmp(reference, pixels, sizeof(pixels)), "clock round trip preserves backdrop");
    }
  }
  ok &= tiled(f, out, chain, blur, window);

  // An inset host and its card must not extend to the output edge or acquire a shared border.
  struct fx_shell_material m = {
      .x = 100,
      .y = 100,
      .width = 200,
      .height = 200,
      .panel_start = 150,
      .panel_end = 250,
      .panel_radius = 10,
      .depth = 40,
      .tint = {1, 0, 0, 1},
      .border = {0, 1, 0, 1},
      .border_width = 2,
  };
  pixman_region32_t inset;
  pixman_region32_init_rect(&inset, 50, 50, 300, 300);
  ok &= wlr_scene_node_set_clip_region(&blur->node, &inset);
  pixman_region32_fini(&inset);
  for (int edge = 0; ok && edge < 4; edge++) {
    m.edge = edge;
    wlr_scene_blur_set_shell_material(blur, &m);
    scene_output_damage_whole(out);
    ok &= draw(f, out, chain, false);
    const bool vertical = edge >= 2;
    const int sign = edge == 0 || edge == 2 ? 1 : -1;
    for (int offset = -2; offset <= 40; offset++) {
      int pos = 200 + sign * (100 + offset) - (sign > 0);
      const uint8_t* p = vertical ? pixels[200][pos] : pixels[pos][200];
      ok &= check(
          p[0] == 0 && (offset > 38 ? p[1] == 255 && p[2] == 0 : p[1] == 0 && p[2] == 255),
          "inset panel has one exposed border and no seam"
      );
    }
    ok &= check(pixels[80][80][2] == 0, "inset leaves backdrop outside host");
  }
  m.edge = 0;
  m.panel_start = 70;
  m.panel_end = 330;
  wlr_scene_blur_set_shell_material(blur, &m);
  scene_output_damage_whole(out);
  ok &= draw(f, out, chain, false);
  ok &= check(pixels[299][200][1] == 0 && pixels[300][200][1] == 0, "no border across wider card");
  ok &= check(pixels[300][80][1] == 255 && pixels[290][80][1] == 0, "overhang has an exposed shoulder");
  ok &= check(pixels[299][99][2] == 255 && pixels[299][99][1] == 0, "overhang curves into host");
  m = (struct fx_shell_material){
      .x = 100,
      .y = 100,
      .width = 200,
      .height = 100,
      .tint = {1, 0, 0, 1},
      .corners = {-20, 20, -20, 0},
      .blur = true,
  };
  wlr_scene_blur_set_shell_material(blur, &m);
  scene_output_damage_whole(out);
  ok &= draw(f, out, chain, false);
  ok &= check(pixels[101][96][2] == 255 && pixels[110][96][2] == 0, "outer bar flare grows sideways");
  ok &= check(pixels[204][298][1] == 0 && pixels[204][290][2] == 0, "inner bar flare grows inward");
  ok &= check(pixels[100][299][1] == 255 && pixels[199][100][2] == 255, "individual rounded and square corners");
  m = (struct fx_shell_material){
      .x = 100,
      .y = 100,
      .width = 200,
      .height = 100,
      .radius = 20,
      .detached = true,
      .reveal = 100,
      .tint = {1, 0, 0, 0.5f},
      .blur = true,
  };
  wlr_scene_blur_set_shell_material(blur, &m);
  scene_output_damage_whole(out);
  ok &= draw(f, out, chain, false);
  const int live = pixels[149][192][0];
  wlr_scene_blur_set_alpha(blur, 0.5f);
  ok &= draw(f, out, chain, false);
  ok &= check(live > 0 && abs(2 * pixels[149][192][0] - live) <= 2, "opacity fades the live backdrop");
  ok &= check(pixels[149][192][2] >= 63 && pixels[149][192][2] < 128, "opacity fades the tint once");
  wlr_scene_blur_set_alpha(blur, 1);
  m.blur = false;
  for (int i = 0; ok && i < 2; i++) {
    if (i == 1) {
      wlr_scene_set_blur_num_passes(scene, 0);
      m.blur = true;
    }
    wlr_scene_blur_set_shell_material(blur, &m);
    scene_output_damage_whole(out);
    ok &= draw(f, out, chain, false);
    ok &= check(
        pixels[149][192][2] >= 127 && pixels[149][192][2] <= 128 && pixels[149][192][0] == 0,
        "disabled blur keeps translucent tint over sharp backdrop"
    );
    ok &= check(pixels[150][192][2] >= 127 && pixels[100][100][2] == 0, "full detached body and rounded corner");
  }
  // A popup contributes an exterior shadow only, at a nonzero origin on the output.
  wlr_scene_node_destroy(&blur->node);
  blur = wlr_scene_blur_create(&scene->tree, 220, 124);
  wlr_scene_node_set_position(&blur->node, 90, 88);
  m = (struct fx_shell_material){
      .x = 10,
      .y = 12,
      .width = 200,
      .height = 100,
      .radius = 20,
      .detached = true,
      .reveal = 112,
      .shadow_alpha = 1,
      .shadow_softness = 9,
      .shadow_y = 2,
  };
  wlr_scene_blur_set_shell_material(blur, &m);
  ok &= draw(f, out, chain, false);
  const uint8_t shade = pixels[204][204][0];
  ok &= check(shade < 255 && pixels[199][204][0] == 255, "popup shadow excludes card interior");
  ok &= check(pixels[212][204][0] == 255 && pixels[204][192][0] == 0, "popup leaves sharp backdrop beyond reach");
  wlr_scene_blur_set_alpha(blur, 0.5f);
  ok &= draw(f, out, chain, false);
  ok &= check(pixels[204][204][0] > shade && pixels[204][204][0] < 255, "popup fade damages its shadow");
  wlr_scene_node_destroy(&blur->node);
  ok &= draw(f, out, chain, false);
  ok &= check(pixels[204][204][0] == 255, "popup removal restores backdrop");

  blur = wlr_scene_blur_create(&scene->tree, 500, 360);
  m.x = m.y = 100;
  m.reveal = 260;
  m.shadow_x = 128;
  m.shadow_y = 80;
  m.shadow_softness = 64;
  m.shadow_alpha = 0.5f;
  m.shadow_color[0] = 1;
  m.shadow_color[1] = 0.5f;
  wlr_scene_blur_set_shell_material(blur, &m);
  ok &= draw(f, out, chain, false);
  const uint8_t tail = pixels[312][352][2];
  ok &= check(tail >= 17 && tail <= 23 && pixels[345][352][2] == 0, "one sigma tail and finite shadow support");
  wlr_scene_blur_set_alpha(blur, 0.5f);
  ok &= draw(f, out, chain, false);
  ok &= check(pixels[312][352][2] > 0 && pixels[312][352][2] < tail, "fade updates far shadow fringe");
  wlr_scene_blur_set_alpha(blur, 1);
  m.shadow_softness = 0;
  wlr_scene_blur_set_shell_material(blur, &m);
  ok &= draw(f, out, chain, false);
  const uint8_t* hard = pixels[279][352];
  ok &= check(
      hard[2] >= 127 && hard[2] <= 128 && hard[1] == 64 && hard[0] == 0 && pixels[280][352][2] == 0,
      "zero softness casts a hard edge with straight color multiplied by alpha once"
  );
  ok &= check(pixels[312][352][2] == 0 && pixels[190][256][2] == 0, "old fringe cleared and interior excluded");
  wlr_scene_node_destroy(&blur->node);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(chain);
  return ok;
}

int main(int argc, char** argv) {
  struct fixture fixture;
  if (!fixture_init(&fixture)) {
    fixture_finish(&fixture);
    return 77;
  }
  (void)create_output_buffer;
  (void)fixture_render_scene;
  (void)fixture_read_display_pixel;
  bool ok = run(&fixture, argc == 2 && strcmp(argv[1], "--preview") == 0);
  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
