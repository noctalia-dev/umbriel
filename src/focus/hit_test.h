#pragma once

#include "scene/ssd_frame_geometry.h"
#include "scene/surface_hit.h"

#include <cstdint>
#include <functional>
#include <optional>

struct wlr_scene;
struct wlr_scene_node;

namespace umbriel {

  class DesktopOutputs;
  class ScratchpadManager;
  class SessionState;
  class View;

  struct SsdFrameHit {
    View* view = nullptr;
    SsdFramePart part = SsdFramePart::None;
    uint32_t edges = 0;
  };

  // One scene walk at a layout point. viewAt and ssdFrameAt both resolve from it, so a caller that needs both for the
  // same point walks the scene once. It is only valid until the scene changes.
  struct SceneHit {
    double lx = 0;
    double ly = 0;
    wlr_scene_node* node = nullptr;
    double sx = 0;
    double sy = 0;
  };

  // What input at a layout point reaches.
  class HitTest {
  public:
    // `carried` names the toplevel a client drag is carrying, if any. Input passes through it, so data-device hit
    // testing and motion reach the surface beneath.
    HitTest(
        wlr_scene* scene, const SessionState& state, const DesktopOutputs& outputs,
        const ScratchpadManager& scratchpads, std::function<const View*()> carried
    );

    SceneHit sceneHitAt(double lx, double ly) const;
    std::optional<SsdFrameHit> ssdFrameAt(double lx, double ly) const { return ssdFrameAt(sceneHitAt(lx, ly)); }
    std::optional<SsdFrameHit> ssdFrameAt(const SceneHit& hit) const;
    SurfaceHit viewAt(double lx, double ly) const { return viewAt(sceneHitAt(lx, ly)); }
    SurfaceHit viewAt(const SceneHit& hit) const;

  private:
    // A modal scratchpad owns its output's pointer: the windows behind it are reached by dismissing it.
    bool behindModalScratchpad(const View* view, const SceneHit& hit) const;

    wlr_scene* m_scene;
    const SessionState& m_state;
    const DesktopOutputs& m_outputs;
    const ScratchpadManager& m_scratchpads;
    std::function<const View*()> m_carried;
  };

} // namespace umbriel
