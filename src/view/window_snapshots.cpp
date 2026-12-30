#include "view/window_snapshots.h"

#include "core/session_state.h"
#include "overview/overview.h"
#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "scene/ssd_frame.h"
#include "scene/surface_colors.h"
#include "view/animation_rules.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <utility>
#include <vector>

namespace umbriel {

  WindowSnapshots::WindowSnapshots(
      View& view, CloseSnapshots& closeSnapshots, const SessionState& session, ScratchpadManager& scratchpads,
      Overview& overview, SurfaceColors& colors
  )
      : m_view(view), m_closeSnapshots(closeSnapshots), m_session(session), m_scratchpads(scratchpads),
        m_overview(overview), m_colors(colors) {}

  CloseSnapshotId WindowSnapshots::captureClosing(Workspace* resolvedWorkspace) {
    if (!m_view.mapped()
        || m_view.presentationSuppressed()
        || !m_view.ownWorkspaceShown()
        || m_session.hidden()
        || m_overview.active()) {
      return kInvalidCloseSnapshot;
    }
    auto close = ruledWindowsOut(m_view.rules().resolved());
    if (!close) {
      // Only a tiled window needs to hold its last frame until the workspace reflows.
      if (!m_view.placement().tiled() || m_view.ownWorkspace() == nullptr) {
        return kInvalidCloseSnapshot;
      }
      close = CloseSnapshotOverrides{.held = true};
    }
    return capture(std::move(*close), true, resolvedWorkspace);
  }

  CloseSnapshotId WindowSnapshots::captureHeld() {
    if (!m_view.mapped()
        || m_view.presentationSuppressed()
        || !m_view.ownWorkspaceShown()
        || m_session.hidden()
        || m_overview.active()) {
      return kInvalidCloseSnapshot;
    }
    return capture({.held = true}, false);
  }

  CloseSnapshotId
  WindowSnapshots::capture(CloseSnapshotOverrides overrides, bool withShadow, Workspace* resolvedWorkspace) {
    // A dialog has no workspace of its own, so its pad was resolved before the attachment link was released.
    Workspace* workspace = resolvedWorkspace != nullptr ? resolvedWorkspace : m_view.ownWorkspace();
    DesktopOutput* output =
        workspace != nullptr && workspace->group() != nullptr ? workspace->group()->output() : m_view.currentOutput();
    if (output == nullptr) {
      return kInvalidCloseSnapshot;
    }

    // Under the output's clipped root, so a snapshot of a view straddling the shared edge stays contained while it
    // fades; a scratchpad snapshot is reparented below into the pad's tree, whose clip (or lack of one) the live member
    // already follows. Server::removeOutput purges this output's snapshots before the DesktopOutput is destroyed. The
    // tree remains at the captured presented box in output-root coordinates; the buffers keep their offsets inside the
    // content subtree.
    wlr_scene_tree* snap = wlr_scene_tree_create(output->viewRoot());
    if (snap == nullptr) {
      return kInvalidCloseSnapshot;
    }
    wlr_scene_node_set_position(&snap->node, m_view.presentation().box().x, m_view.presentation().box().y);
    if (!wlr_scene_node_copy_fractional_transform_for_snapshot(&snap->node, &m_view.sceneTree()->node)) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }
    if (!umbrielfx_scene_node_share_capture_policy(&snap->node, &m_view.sceneTree()->node)) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }
    wlr_scene_tree* content = wlr_scene_tree_create(snap);
    if (content == nullptr) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }

    std::vector<BorderSnapshot> snapBorders;
    m_view.chrome().decoration().snapshotBorders(
        snap, m_view.focusChrome().innerColor().current(), m_view.focusChrome().outerColor().current(),
        m_view.opacity().effective(), snapBorders
    );
    if (m_view.chrome().ssdFrame() != nullptr && m_view.chrome().titleBarHeight() > 0) {
      m_view.chrome().ssdFrame()->snapshot(snap);
    }

    // Copy client surfaces. Chrome snapshots already own their label buffers.
    struct CopyCtx {
      wlr_scene_tree* snap;
      const SurfaceColors& colors;
      int rootX;
      int rootY;
      int buffersCopied;
    };
    CopyCtx ctx{content, m_colors, m_view.contentTree()->node.x, m_view.contentTree()->node.y, 0};
    wlr_scene_node_for_each_buffer(
        &m_view.contentTree()->node,
        [](wlr_scene_buffer* src, int sx, int sy, void* data) {
          auto* c = static_cast<CopyCtx*>(data);
          if (src->buffer == nullptr || !src->node.enabled) {
            return;
          }
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(src);
          if (sceneSurface == nullptr) {
            return;
          }
          wlr_scene_buffer* copy = wlr_scene_buffer_create(c->snap, src->buffer);
          if (copy == nullptr) {
            return;
          }
          wlr_scene_node_set_position(&copy->node, sx - c->rootX, sy - c->rootY);
          if (src->dst_width > 0 && src->dst_height > 0) {
            wlr_scene_buffer_set_dest_size(copy, src->dst_width, src->dst_height);
          }
          if (src->src_box.width > 0 && src->src_box.height > 0) {
            wlr_scene_buffer_set_source_box(copy, &src->src_box);
          }
          wlr_scene_buffer_set_transform(copy, src->transform);
          wlr_scene_buffer_set_corner_radii(copy, src->corners);
          wlr_scene_buffer_set_corner_box(copy, &src->corner_box);
          wlr_scene_buffer_set_opacity(copy, src->opacity);
          wlr_scene_node_set_clip_region(&copy->node, wlr_scene_node_get_clip_region(&src->node));
          wlr_scene_buffer_copy_color(copy, src);
          c->colors.apply(sceneSurface->surface, copy);
          ++c->buffersCopied;
        },
        &ctx
    );

    if (ctx.buffersCopied == 0) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }
    // The copy keeps the unfocused shade, so a window closing unfocused does not brighten as it goes.
    if (m_view.focusChrome().shade() != nullptr && m_view.focusChrome().shade()->node.enabled) {
      if (wlr_scene_rect* shade = wlr_scene_rect_create(
              content, m_view.focusChrome().shade()->width, m_view.focusChrome().shade()->height,
              m_view.focusChrome().shade()->color
          )) {
        shade->accepts_input = false;
        wlr_scene_node_set_position(
            &shade->node, m_view.focusChrome().shade()->node.x, m_view.focusChrome().shade()->node.y
        );
        wlr_scene_rect_set_corner_radii(shade, m_view.focusChrome().shade()->corners);
      }
    }

    wlr_scene_node_copy_animations_for_snapshot(&snap->node, &m_view.contentTree()->node);
    // Window and overlay effects live on the surface tree; the snapshot's content tree takes them over with time
    // frozen. Clear any in-flight resize crossfade from the snapshot copy.
    if (m_view.effectBindings().effects().needsSurface()) {
      if (wlr_scene_node* surface = m_view.surfaceNode()) {
        wlr_scene_node_copy_animations_for_snapshot(&content->node, surface);
        wlr_scene_node_set_animation(&content->node, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
      }
    }
    // A close snapshot owns its windows_out lifecycle. Keep a possible interrupted windows_in effect, but do not
    // freeze windows_move into the snapshot.
    wlr_scene_node_set_animation(&snap->node, static_cast<unsigned>(AnimationEvent::WindowsMove), nullptr, nullptr);
    const auto shadow = withShadow ? m_view.chrome().decoration().snapshotShadow(
                                         output->viewRoot(), &snap->node, m_view.chrome().decoration().shadowPooled()
                                     )
                                   : ShadowSnapshot{};
    const CloseSnapshotId id = m_closeSnapshots.add(
        output,
        {.tree = snap,
         .content = content,
         .borders = std::move(snapBorders),
         .box = m_view.presentation().box(),
         .shadow = shadow,
         .frame = m_view.chrome().frame()},
        std::move(overrides)
    );
    // A pad draws its members above its dim rect and blur, so a fading member joins the pad's own tree. The pad
    // workspace then hides and fades it with the pad.
    if (id != kInvalidCloseSnapshot && workspace != nullptr && workspace->scratchpad()) {
      if (wlr_scene_tree* padTree = workspace->tree(); padTree != nullptr) {
        if (shadow.tree != nullptr) {
          wlr_scene_node_reparent(&shadow.tree->node, padTree);
        }
        wlr_scene_node_reparent(&snap->node, padTree);
      }
      // The copied buffers and chrome already carry the pad's fade as it stood here; the pad's later fades apply
      // relative to this, so an interrupted show does not attenuate the capture twice.
      m_closeSnapshots.find(id)->setFadeReference(m_scratchpads.pads().fadeFor(workspace));
    }
    wlr_output_schedule_frame(output->wlr());
    return id;
  }

} // namespace umbriel
