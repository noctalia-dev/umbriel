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

  bool hasFullNodeClip(const wlr_scene_node& node, int width, int height) {
    const pixman_region32_t* clip = wlr_scene_node_get_clip_region(&node);
    if (clip == nullptr) {
      return false;
    }
    pixman_region32_t expected;
    pixman_region32_init_rect(&expected, 0, 0, width, height);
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

  umbriel::SurfaceBlur blur;
  const wlr_box box{0, 0, 200, 100};
  pixman_region32_t region = rect(0, 0, 100, 100);
  blur.update(
      &scene->tree, nullptr, box, box, corner_radii_none(), nullptr, {}, 1.0F, nullptr,
      umbriel::ClientBlurRegion{.region = &region, .source = box}
  );

  wlr_scene_blur* node = onlyBlurChild(scene->tree);
  CHECK(node != nullptr);
  if (node != nullptr) {
    CHECK(node->node.enabled);
    CHECK_EQ(node->width, 200);
    CHECK_EQ(node->height, 100);
    CHECK(hasFullNodeClip(node->node, 200, 100));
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

  umbriel::SurfaceBlur blur;
  const wlr_box box{0, 0, 200, 100};
  umbriel::SurfaceBlurOptions options;
  options.enabled = true;
  options.ignoreAlpha = 0.35F;
  pixman_region32_t region = rect(50, 0, 100, 100);
  blur.update(
      &scene->tree, nullptr, box, box, corner_radii_none(), nullptr, options, 1.0F, nullptr,
      umbriel::ClientBlurRegion{.region = &region, .source = box}
  );

  wlr_scene_blur* node = onlyBlurChild(scene->tree);
  CHECK(node != nullptr);
  if (node != nullptr) {
    CHECK(hasFullNodeClip(node->node, 200, 100));
    CHECK_EQ(node->ignore_alpha, 0.0F);
  }

  pixman_region32_fini(&region);
  wlr_scene_node_destroy(&scene->tree.node);
}

// An empty region is a client saying "no blur here", not a missing request.
UMBRIEL_TEST(emptyClientRegionSuppressesBlur) {
  wlr_scene* scene = wlr_scene_create();
  CHECK(scene != nullptr);
  if (scene == nullptr) {
    return;
  }

  umbriel::SurfaceBlur blur;
  const wlr_box box{0, 0, 200, 100};
  umbriel::SurfaceBlurOptions options;
  options.enabled = true;
  options.ignoreAlpha = 0.35F;
  pixman_region32_t region;
  pixman_region32_init(&region);
  blur.update(
      &scene->tree, nullptr, box, box, corner_radii_none(), nullptr, options, 1.0F, nullptr,
      umbriel::ClientBlurRegion{.region = &region, .source = box}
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

  umbriel::SurfaceBlur blur;
  const wlr_box box{0, 0, 200, 100};
  blur.update(&scene->tree, nullptr, box, box, corner_radii_none(), nullptr, {}, 0.5F, nullptr, {});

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

  umbriel::SurfaceBlur blur;
  const wlr_box box{0, 0, 200, 100};
  pixman_region32_t region = rect(0, 0, 100, 100);
  blur.update(
      &scene->tree, nullptr, box, box, corner_radii_none(), nullptr, {}, 1.0F, nullptr,
      umbriel::ClientBlurRegion{.region = &region, .source = box}
  );
  wlr_scene_blur* node = onlyBlurChild(scene->tree);
  CHECK(node != nullptr);

  blur.update(&scene->tree, nullptr, box, box, corner_radii_none(), nullptr, {}, 0.5F, nullptr, {});
  CHECK(node != nullptr);
  if (node != nullptr) {
    CHECK(!node->node.enabled);
  }

  pixman_region32_fini(&region);
  wlr_scene_node_destroy(&scene->tree.node);
}

int main() { return RUN_TESTS(); }
