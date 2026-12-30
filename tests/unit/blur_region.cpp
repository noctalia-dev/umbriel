// Client-requested blur uses a filtered region mask while keeping the surface-sized node.
#include "check.h"
#include "scene/surface_blur.h"

// clang-format off
#include "wlr.h"
// clang-format on

namespace {

  pixman_region32_t rect(int x1, int y1, int x2, int y2) {
    pixman_region32_t region;
    pixman_region32_init_rect(&region, x1, y1, static_cast<unsigned>(x2 - x1), static_cast<unsigned>(y2 - y1));
    return region;
  }

  bool hasClip(const wlr_scene_node& node, int x1, int y1, int x2, int y2) {
    const pixman_region32_t* clip = wlr_scene_node_get_clip_region(&node);
    if (clip == nullptr) {
      return false;
    }
    pixman_region32_t expected = rect(x1, y1, x2, y2);
    const bool equal = pixman_region32_equal(clip, &expected);
    pixman_region32_fini(&expected);
    return equal;
  }

  wlr_scene_blur* onlyBlurChild(wlr_scene_tree& tree) {
    CHECK(!wl_list_empty(&tree.children));
    if (wl_list_empty(&tree.children)) {
      return nullptr;
    }
    wlr_scene_node* child;
    child = wl_container_of(tree.children.next, child, link);
    CHECK_EQ(child->type, WLR_SCENE_NODE_BLUR);
    if (child->type != WLR_SCENE_NODE_BLUR) {
      return nullptr;
    }
    return wlr_scene_blur_from_node(child);
  }

} // namespace

UMBRIEL_TEST(clientBlurRegionKeepsTheWholeSurfaceNode) {
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  if (scene == nullptr) {
    return;
  }

  umbriel::SurfaceBlur blur{nullptr};
  const wlr_box box{0, 0, 200, 100};
  pixman_region32_t region = rect(0, 0, 100, 100);
  blur.update(
      &scene->tree, nullptr,
      {.node = box, .surface = box, .corners = corner_radii_none(), .client = {.region = &region, .source = box}}
  );

  wlr_scene_blur* node = onlyBlurChild(scene->tree);
  CHECK(node != nullptr);
  if (node != nullptr) {
    CHECK(node->node.enabled);
    CHECK_EQ(node->width, 200);
    CHECK_EQ(node->height, 100);
    CHECK(hasClip(node->node, 0, 0, 101, 100));
    CHECK_EQ(node->ignore_alpha, 0.0F);
  }

  pixman_region32_fini(&region);
  wlr_scene_node_destroy(&scene->tree.node);
}

// A request replaces the rule's whole-surface blur; the rule can stay enabled.
UMBRIEL_TEST(clientBlurRegionRestrictsRuleBlur) {
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  if (scene == nullptr) {
    return;
  }

  umbriel::SurfaceBlur blur{nullptr};
  const wlr_box box{0, 0, 200, 100};
  umbriel::SurfaceBlurOptions options;
  options.enabled = true;
  options.ignoreAlpha = 0.35F;
  pixman_region32_t region = rect(50, 0, 100, 100);
  blur.update(
      &scene->tree, nullptr,
      {.node = box, .surface = box, .corners = corner_radii_none(), .client = {.region = &region, .source = box}},
      options
  );

  wlr_scene_blur* node = onlyBlurChild(scene->tree);
  CHECK(node != nullptr);
  if (node != nullptr) {
    CHECK(hasClip(node->node, 49, 0, 101, 100));
    CHECK_EQ(node->ignore_alpha, 0.0F);
  }

  pixman_region32_fini(&region);
  wlr_scene_node_destroy(&scene->tree.node);
}

// A shape clips the client but never the compositor-owned title band, with or without a request.
UMBRIEL_TEST(blurClipKeepsTheTitleAboveShapedContent) {
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  if (scene == nullptr) {
    return;
  }
  wlr_scene_buffer* mask = wlr_scene_buffer_create(&scene->tree, nullptr);
  CHECK(mask != nullptr);
  if (mask == nullptr) {
    wlr_scene_node_destroy(&scene->tree.node);
    return;
  }
  pixman_region32_t shape = rect(10, 0, 90, 60);
  wlr_scene_node_set_clip_region(&mask->node, &shape);
  umbriel::SurfaceBlur blur{nullptr};
  const wlr_box box{0, 0, 100, 60};
  umbriel::SurfaceBlurOptions options;
  options.enabled = true;
  options.frameTop = 12;
  pixman_region32_t request = rect(5, 20, 55, 40);
  for (bool requested : {false, true}) {
    blur.update(
        &scene->tree, nullptr,
        {.node = box,
         .surface = box,
         .corners = corner_radii_none(),
         .surfaceOpacity = 0.5F,
         .mask = mask,
         .client = {.region = requested ? &request : nullptr, .source = box}},
        options
    );
    CHECK(blur.node() != nullptr);
    if (blur.node() == nullptr) {
      break;
    }
    const auto* clip = wlr_scene_node_get_clip_region(&blur.node()->node);
    pixman_region32_t expected = rect(0, 0, 100, 12);
    if (requested) {
      pixman_region32_union_rect(&expected, &expected, 10, 31, 46, 22);
    } else {
      pixman_region32_union_rect(&expected, &expected, 10, 12, 80, 60);
    }
    CHECK(clip != nullptr && pixman_region32_equal(clip, &expected));
    pixman_region32_fini(&expected);
  }
  pixman_region32_fini(&request);
  pixman_region32_fini(&shape);
  wlr_scene_node_destroy(&scene->tree.node);
}

// An empty region is a client saying "no blur here", not a missing request.
UMBRIEL_TEST(emptyClientRegionSuppressesBlur) {
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  if (scene == nullptr) {
    return;
  }

  umbriel::SurfaceBlur blur{nullptr};
  const wlr_box box{0, 0, 200, 100};
  umbriel::SurfaceBlurOptions options;
  options.enabled = true;
  options.ignoreAlpha = 0.35F;
  pixman_region32_t region;
  pixman_region32_init(&region);
  blur.update(
      &scene->tree, nullptr,
      {.node = box, .surface = box, .corners = corner_radii_none(), .client = {.region = &region, .source = box}},
      options
  );

  CHECK(wl_list_empty(&scene->tree.children));

  pixman_region32_fini(&region);
  wlr_scene_node_destroy(&scene->tree.node);
}

// No request and no rule leaves the surface alone, even though it looks transparent.
UMBRIEL_TEST(noRequestAndNoRuleSkipsBlur) {
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  if (scene == nullptr) {
    return;
  }

  umbriel::SurfaceBlur blur{nullptr};
  const wlr_box box{0, 0, 200, 100};
  blur.update(
      &scene->tree, nullptr, {.node = box, .surface = box, .corners = corner_radii_none(), .surfaceOpacity = 0.5F}
  );

  CHECK(wl_list_empty(&scene->tree.children));

  wlr_scene_node_destroy(&scene->tree.node);
}

// Dropping the request turns the blur off again on the next update.
UMBRIEL_TEST(clearedClientRegionRemovesBlur) {
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  if (scene == nullptr) {
    return;
  }

  umbriel::SurfaceBlur blur{nullptr};
  const wlr_box box{0, 0, 200, 100};
  pixman_region32_t region = rect(0, 0, 100, 100);
  blur.update(
      &scene->tree, nullptr,
      {.node = box, .surface = box, .corners = corner_radii_none(), .client = {.region = &region, .source = box}}
  );
  wlr_scene_blur* node = onlyBlurChild(scene->tree);
  CHECK(node != nullptr);

  blur.update(
      &scene->tree, nullptr, {.node = box, .surface = box, .corners = corner_radii_none(), .surfaceOpacity = 0.5F}
  );
  CHECK(node != nullptr);
  if (node != nullptr) {
    CHECK(!node->node.enabled);
  }

  pixman_region32_fini(&region);
  wlr_scene_node_destroy(&scene->tree.node);
}

int main() { return RUN_TESTS(); }
