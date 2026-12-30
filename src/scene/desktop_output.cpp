#include "scene/desktop_output.h"

#include "config/store.h"
#include "core/animation_clock.h"
#include "core/log.h"
#include "core/vblank.h"
#include "scene/desktop_outputs.h"
#include "scene/output_effects.h"
#include "scene/scene_context.h"
#include "scene/scene_roots.h"
#include "wlr.h"

#include <cassert>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    void watchUpdates(const wlr_output& output, wlr_scene_tree& tree, wl_listener& listener) {
      if (!wlr_scene_node_add_update_listener(&tree.node, &listener)) {
        kLog.error("output '{}': failed to watch background scene updates", output.name);
        std::abort();
      }
    }

    void stopWatching(wl_listener& listener) {
      if (listener.link.next != nullptr) {
        wl_list_remove(&listener.link);
        listener.link.next = nullptr;
      }
    }
  } // namespace

  DesktopOutput::DesktopOutput(const SceneContext& scene, const SessionState& session, wlr_output* output)
      : m_outputs(scene.outputs), m_roots(scene.roots), m_output(output),
        m_effects(std::make_unique<OutputEffects>(*this, scene.effects, scene.clock, session)) {
    m_output->data = this;
    m_outputs.add(*this);
  }

  DesktopOutput::~DesktopOutput() {
    disconnect();
    stopWatching(m_backgroundPopupUpdate);
    stopWatching(m_backgroundUpdate);
    for (wlr_scene_tree* tree : m_layerTrees) {
      wlr_scene_node_destroy(&tree->node);
    }
    for (wlr_scene_tree* tree : m_layerPopupTrees) {
      wlr_scene_node_destroy(&tree->node);
    }
    for (wlr_scene_tree* root : {m_viewRoot, m_fullscreenRoot, m_pinnedRoot}) {
      wlr_scene_node_destroy(&root->node);
    }
    m_outputs.remove(*this);
  }

  DesktopOutput* DesktopOutput::from(const wlr_output* output) {
    return output != nullptr ? static_cast<DesktopOutput*>(output->data) : nullptr;
  }

  OutputIdentity DesktopOutput::identity() const {
    const auto text = [](const char* value) { return value != nullptr ? std::string_view(value) : std::string_view(); };
    return {
        .connector = text(m_output->name),
        .make = text(m_output->make),
        .model = text(m_output->model),
        .serial = text(m_output->serial),
    };
  }

  void DesktopOutput::createTrees() {
    for (uint32_t layer = 0; layer < kLayerCount; ++layer) {
      m_layerTrees[layer] = wlr_scene_tree_create(m_roots.shellLayer(layer));
      m_layerPopupTrees[layer] = wlr_scene_tree_create(m_roots.shellLayer(layer));
    }
    m_viewRoot = wlr_scene_tree_create(m_roots.tree(SceneRoot::Windows));
    m_fullscreenRoot = wlr_scene_tree_create(m_roots.tree(SceneRoot::Fullscreen));
    m_pinnedRoot = wlr_scene_tree_create(m_roots.tree(SceneRoot::Pinned));
    m_backgroundUpdate.notify = onBackgroundUpdate;
    watchUpdates(*m_output, *m_layerTrees[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND], m_backgroundUpdate);
    m_backgroundPopupUpdate.notify = onBackgroundPopupUpdate;
    watchUpdates(*m_output, *m_layerPopupTrees[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND], m_backgroundPopupUpdate);
  }

  void DesktopOutput::onBackgroundUpdate(wl_listener* listener, void* /*data*/) {
    DesktopOutput* self;
    self = wl_container_of(listener, self, m_backgroundUpdate);
    self->markBlurBackgroundDirty();
  }

  void DesktopOutput::onBackgroundPopupUpdate(wl_listener* listener, void* /*data*/) {
    DesktopOutput* self;
    self = wl_container_of(listener, self, m_backgroundPopupUpdate);
    self->markBlurBackgroundDirty();
  }

  void DesktopOutput::disconnect() {
    m_desktopEnabled = false;
    if (m_output->data == this) {
      m_output->data = nullptr;
    }
    if (m_optimizedBlur != nullptr) {
      wlr_scene_node_destroy(&m_optimizedBlur->node);
      m_optimizedBlur = nullptr;
    }
  }

  void DesktopOutput::placeInLayout(int x, int y) {
    wlr_output_layout_add(m_outputs.layout(), m_output, x, y);
    bindToLayout();
  }

  void DesktopOutput::bindToLayout() {
    // Removing the output from the layout unbinds it. No-op while it is still bound.
    wlr_scene_output_layout_add_output(
        m_outputs.sceneLayout(), wlr_output_layout_get(m_outputs.layout(), m_output), m_sceneOutput
    );
  }

  void DesktopOutput::leaveLayout() { wlr_output_layout_remove(m_outputs.layout(), m_output); }

  wlr_scene_tree* DesktopOutput::layerTree(uint32_t layer) const {
    return m_layerTrees[layer < kLayerCount ? layer : static_cast<uint32_t>(ZWLR_LAYER_SHELL_V1_LAYER_TOP)];
  }

  wlr_scene_tree* DesktopOutput::layerPopupTree(uint32_t layer) const {
    assert(layer < kLayerCount);
    return m_layerPopupTrees[layer];
  }

  wlr_box DesktopOutput::layoutBox() const {
    wlr_box box{.x = m_arrangedLayoutX, .y = m_arrangedLayoutY, .width = 0, .height = 0};
    wlr_output_effective_resolution(m_output, &box.width, &box.height);
    if (const wlr_output_layout_output* layoutOutput = wlr_output_layout_get(m_outputs.layout(), m_output)) {
      box.x = layoutOutput->x;
      box.y = layoutOutput->y;
    }
    return box;
  }

  wlr_box DesktopOutput::usableArea() const {
    wlr_box area = m_localUsableArea;
    const wlr_box box = layoutBox();
    area.x += box.x;
    area.y += box.y;
    return area;
  }

  void DesktopOutput::setTopLayerAboveScratchpad(bool above) {
    if (above == m_topLayerAboveScratchpad || m_layerTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP] == nullptr) {
      return;
    }
    m_topLayerAboveScratchpad = above;
    wlr_scene_tree* parent =
        above ? m_roots.tree(SceneRoot::ScratchpadChrome) : m_roots.shellLayer(ZWLR_LAYER_SHELL_V1_LAYER_TOP);
    wlr_scene_node_reparent(&m_layerTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP]->node, parent);
    wlr_scene_node_reparent(&m_layerPopupTrees[ZWLR_LAYER_SHELL_V1_LAYER_TOP]->node, parent);
    if (!above) {
      m_hooks.topLayerSettled();
    }
  }

  bool DesktopOutput::stackFullscreen(bool aboveTopLayer) {
    wlr_scene_tree* parent = m_roots.tree(aboveTopLayer ? SceneRoot::Fullscreen : SceneRoot::Windows);
    if (m_fullscreenRoot->node.parent != parent) {
      wlr_scene_node_reparent(&m_fullscreenRoot->node, parent);
      if (!aboveTopLayer) {
        wlr_scene_node_place_above(&m_fullscreenRoot->node, &m_viewRoot->node);
      }
    }
    return std::exchange(m_fullscreenAboveTopLayer, aboveTopLayer) != aboveTopLayer;
  }

  void DesktopOutput::markDirty(Dirty what) {
    m_dirty |= what;
    wlr_output_schedule_frame(m_output);
  }

  Dirty DesktopOutput::takeDirty() { return std::exchange(m_dirty, Dirty::None); }

  void DesktopOutput::placeTrees(const wlr_box& layerArea, const wlr_box& outputArea) {
    const int x = m_sceneOutput->x;
    const int y = m_sceneOutput->y;
    // Layer trees are output-local; pin them to the scene-output origin. They are clipped to the output like the
    // content roots below, so a layer surface (or its popup) larger than its output, or pushed past an edge by its
    // margins, never renders on, or takes input from, a neighbouring output.
    for (const auto* trees : {&m_layerTrees, &m_layerPopupTrees}) {
      for (wlr_scene_tree* tree : *trees) {
        wlr_scene_node_set_position(&tree->node, x, y);
        wlr_scene_tree_set_clip(tree, &layerArea);
      }
    }
    // Content roots are clipped to this output's layout box, not repositioned: views are laid out in layout
    // coordinates.
    const wlr_box outputBox{.x = x, .y = y, .width = outputArea.width, .height = outputArea.height};
    for (wlr_scene_tree* root : {m_viewRoot, m_fullscreenRoot, m_pinnedRoot}) {
      wlr_scene_tree_set_clip(root, &outputBox);
    }
    m_arrangedLayoutX = x;
    m_arrangedLayoutY = y;
  }

  bool DesktopOutput::adoptArrangement(const wlr_box& layerArea, const wlr_box& outputArea, const wlr_box& usable) {
    updateOptimizedBlur(outputArea);
    placeTrees(layerArea, outputArea);
    m_localUsableArea = usable;
    const wlr_box area = usableArea();
    if (wlr_box_equal(&area, &m_arrangedUsableArea)) {
      return false;
    }
    m_arrangedUsableArea = area;
    return true;
  }

  void DesktopOutput::updateOptimizedBlur(const wlr_box& fullArea) {
    const auto& blur = config().appearance.blur;
    if (!blur.enabled || !config().optimizedBlurNeeded()) {
      if (m_optimizedBlur != nullptr) {
        wlr_scene_node_destroy(&m_optimizedBlur->node);
        m_optimizedBlur = nullptr;
      }
      if (!blur.enabled) {
        fx_renderer_clear_output_effect_buffers(m_output);
      }
      return;
    }

    if (m_optimizedBlur == nullptr) {
      m_optimizedBlur = wlr_scene_optimized_blur_create(
          m_roots.shellLayer(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND), fullArea.width, fullArea.height
      );
      if (m_optimizedBlur == nullptr) {
        return;
      }
    }

    const bool changed = m_optimizedBlur->node.x != m_sceneOutput->x
        || m_optimizedBlur->node.y != m_sceneOutput->y
        || m_optimizedBlur->width != fullArea.width
        || m_optimizedBlur->height != fullArea.height;
    wlr_scene_node_set_enabled(&m_optimizedBlur->node, true);
    wlr_scene_node_set_position(&m_optimizedBlur->node, m_sceneOutput->x, m_sceneOutput->y);
    wlr_scene_optimized_blur_set_size(m_optimizedBlur, fullArea.width, fullArea.height);
    if (changed) {
      wlr_scene_optimized_blur_mark_dirty(m_optimizedBlur);
    }
  }

  void DesktopOutput::markBlurBackgroundDirty() {
    if (m_optimizedBlur != nullptr && !m_optimizedBlur->dirty) {
      wlr_scene_optimized_blur_mark_dirty(m_optimizedBlur);
    }
  }

  void DesktopOutput::recordPresentation(uint64_t presentNs, uint64_t refreshNs) {
    m_lastPresentNs = presentNs;
    m_refreshNs = refreshNs;
  }

  double DesktopOutput::latestVblankMsec(const AnimationClock& clock) const {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t nowNs = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
    const uint64_t vblankNs = latestVblankNs(nowNs, m_lastPresentNs, m_refreshNs);
    const uint64_t sampleNs = vblankNs != 0 ? vblankNs : nowNs;
    return clock.frameMsec(static_cast<double>(sampleNs) / 1e6);
  }

  void DesktopOutput::notifySurfaceScaleIter(wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
    const auto* self = static_cast<DesktopOutput*>(data);
    if (surface == nullptr || self == nullptr) {
      return;
    }
    wlr_fractional_scale_v1_notify_scale(surface, self->m_output->scale);
    wlr_surface_set_preferred_buffer_scale(surface, static_cast<int32_t>(std::ceil(self->m_output->scale)));
  }

} // namespace umbriel
