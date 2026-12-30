#include "output/boundary_frames.h"

#include "config/config.h"
#include "core/log.h"
#include "core/session_state.h"
#include "scene/desktop_output.h"
#include "scene/scene_roots.h"
#include "wlr.h"

extern "C" {
#include <wlr/util/transform.h>
}

#include <cmath>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");
    constexpr int kStartupFrameTimeoutMs = 5000;

    // Where the scene output lands once `state` is committed.
    wlr_box pendingBox(const wlr_output& output, const wlr_output_state& state, const wlr_scene_output& sceneOutput) {
      int width = output.width;
      int height = output.height;
      if ((state.committed & WLR_OUTPUT_STATE_MODE) != 0) {
        if (state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED && state.mode != nullptr) {
          width = state.mode->width;
          height = state.mode->height;
        } else if (state.mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM) {
          width = state.custom_mode.width;
          height = state.custom_mode.height;
        }
      }

      const wl_output_transform transform =
          (state.committed & WLR_OUTPUT_STATE_TRANSFORM) != 0 ? state.transform : output.transform;
      wlr_output_transform_coords(transform, &width, &height);
      const float scale = (state.committed & WLR_OUTPUT_STATE_SCALE) != 0 ? state.scale : output.scale;
      if (scale > 0.0F) {
        width = static_cast<int>(std::ceil(static_cast<double>(width) / scale));
        height = static_cast<int>(std::ceil(static_cast<double>(height) / scale));
      }
      return {.x = sceneOutput.x, .y = sceneOutput.y, .width = width, .height = height};
    }
  } // namespace

  void BoundaryFrames::MaskDeleter::operator()(wlr_scene_rect* mask) const {
    if (wallpaper != nullptr) {
      wlr_scene_node_place_below(wallpaper, background);
    }
    wlr_scene_node_destroy(&mask->node);
  }

  BoundaryFrames::BoundaryFrames(
      const DesktopOutput& output, const SceneRoots& roots, const SessionState& session, const SessionHandoff& handoff
  )
      : m_output(output), m_roots(roots), m_session(session), m_handoff(handoff) {}

  BoundaryFrames::~BoundaryFrames() { clearStartupFrame(); }

  void BoundaryFrames::start() {
    m_startup = m_handoff.startupFrame(&m_output.sceneOutput()->scene->tree, m_output.wlr()->name);
    if (m_startup.node == nullptr) {
      return;
    }
    wlr_scene_node_place_below(m_startup.node, &m_roots.tree(SceneRoot::ShellBackground)->node);
    // The greeter keeps its public background for prompt recovery. A desktop may never start a wallpaper client.
    if (m_session.login()) {
      return;
    }
    m_startupTimer = wl_event_loop_add_timer(m_output.wlr()->event_loop, onStartupTimeout, this);
    if (m_startupTimer == nullptr || wl_event_source_timer_update(m_startupTimer, kStartupFrameTimeoutMs) < 0) {
      clearStartupFrame();
    }
  }

  int BoundaryFrames::onStartupTimeout(void* data) {
    static_cast<BoundaryFrames*>(data)->clearStartupFrame();
    return 0;
  }

  void BoundaryFrames::clearStartupFrame() {
    if (m_startupTimer != nullptr) {
      wl_event_source_remove(m_startupTimer);
      m_startupTimer = nullptr;
    }
    if (m_startup.node != nullptr) {
      wlr_scene_node_destroy(m_startup.node);
      m_startup = {};
    }
  }

  void BoundaryFrames::placeStartupFrame(const wlr_output_state* pending) const {
    if (m_startup.node != nullptr) {
      m_startup.place(
          pending != nullptr ? pendingBox(*m_output.wlr(), *pending, *m_output.sceneOutput()) : m_output.layoutBox()
      );
    }
  }

  void BoundaryFrames::liftAbove(wlr_scene_rect& lockBlank) const {
    // Keep only the public frame behind a managed greeter. A replacement
    // client can take over without leaving the previous prompt on screen.
    if (lockBlank.node.enabled && m_startup.node->parent != lockBlank.node.parent) {
      wlr_scene_node_reparent(m_startup.node, lockBlank.node.parent);
      wlr_scene_node_place_above(m_startup.node, &lockBlank.node);
    }
  }

  BoundaryFrames::Mask BoundaryFrames::mask(const wlr_output_state& state) const {
    const char* name = m_output.wlr()->name;
    const wlr_box box = pendingBox(*m_output.wlr(), state, *m_output.sceneOutput());
    if (box.width <= 0 || box.height <= 0) {
      kLog.error("output '{}': configured frame has no secure logical extent", name);
      return nullptr;
    }
    auto color = config().colors.backdrop;
    color[3] = 1.0F;
    wlr_scene_rect* rect =
        wlr_scene_rect_create(&m_output.sceneOutput()->scene->tree, box.width, box.height, color.data());
    if (rect == nullptr) {
      kLog.error("output '{}': failed to create secure mask for configured frame", name);
      return nullptr;
    }
    wlr_scene_node_set_position(&rect->node, box.x, box.y);
    wlr_scene_node_raise_to_top(&rect->node);
    // Only the private login compositor may show the public image over a locked output.
    wlr_scene_node* wallpaper = m_startup.node;
    if (wallpaper != nullptr && wallpaper->parent == rect->node.parent && (!m_session.hidden() || m_session.login())) {
      m_startup.place(box);
      wlr_scene_node_place_above(wallpaper, &rect->node);
      return Mask(rect, MaskDeleter{wallpaper, &m_roots.tree(SceneRoot::ShellBackground)->node});
    }
    return Mask(rect);
  }

  bool BoundaryFrames::handoffSettled() const {
    return !m_output.wlr()->enabled || wlr_output_is_wl(m_output.wlr()) || m_handoffPresented.has_value();
  }

  bool BoundaryFrames::handoffDue() const {
    return !handoffSettled() && !m_handoffCommit && !m_output.wlr()->frame_pending;
  }

  void BoundaryFrames::drawHandoff(wlr_renderer* renderer, bool hdr) {
    wlr_output* output = m_output.wlr();
    wlr_output_state state{};
    wlr_output_state_init(&state);
    bool submitted = false;
    const std::unique_ptr<wlr_texture, decltype(&wlr_texture_destroy)> frame(
        m_handoff.exitFrame(renderer, output->name), wlr_texture_destroy
    );
    auto* pass = frame ? wlr_scene_output_begin_final_pass(m_output.sceneOutput(), &state) : nullptr;
    // A failed color pass can still show the public image on SDR. Never send raw SDR pixels to a PQ output.
    const bool drawWallpaper = frame && (pass != nullptr || !hdr);
    if (pass == nullptr) {
      pass = wlr_output_begin_render_pass(output, &state, nullptr);
    }
    if (pass != nullptr) {
      const wlr_render_rect_options clear{
          .box = {0, 0, output->width, output->height},
          .color = {0.0F, 0.0F, 0.0F, 1.0F},
          .clip = nullptr,
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      };
      wlr_render_pass_add_rect(pass, &clear);
      if (drawWallpaper) {
        SessionHandoff::draw(pass, frame.get(), *output);
      }
      if (wlr_render_pass_submit(pass)) {
        m_handoffCommit = output->commit_seq + 1;
        submitted = wlr_output_commit_state(output, &state);
      }
    }
    wlr_output_state_finish(&state);
    if (!submitted) {
      m_handoffPresented = false;
    }
  }

  void BoundaryFrames::finishHandoff() {
    wlr_output* output = m_output.wlr();
    if (!output->enabled || wlr_output_is_wl(output) || m_handoffPresented.value_or(false)) {
      return;
    }
    // A missed page flip cannot be treated as confirmation that the old desktop is gone.
    kLog.warn("output '{}': could not confirm the handoff frame, disabling output", output->name);
    wlr_output_state state{};
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, false);
    if (!wlr_output_commit_state(output, &state)) {
      kLog.error("output '{}': failed to disable output during shutdown", output->name);
    }
    wlr_output_state_finish(&state);
  }

  void BoundaryFrames::presented(const wlr_output_event_present& event) {
    const bool handoff = m_handoffCommit == event.commit_seq;
    if (event.presented && (!m_firstPresented || handoff)) {
      const auto ns = static_cast<int64_t>(event.when.tv_sec) * 1'000'000'000 + event.when.tv_nsec;
      kLog.info(
          "output '{}': {} frame presented at {} ns (commit {})", m_output.wlr()->name, handoff ? "handoff" : "first",
          ns, event.commit_seq
      );
      m_firstPresented = true;
    }
    if (handoff) {
      m_handoffPresented = event.presented;
    }
  }

} // namespace umbriel
