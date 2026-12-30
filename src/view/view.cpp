#include "view/view.h"

#include "config/config.h"
#include "config/resolve.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/ssd_frame.h"
#include "scene/surface_blur.h"
#include "server/color_manager.h"
#include "server/keyboards.h"
#include "server/server.h"
#include "server/toplevel_icon_protocol.h"
extern "C" {
#include <umbrielfx/render/effect.h>
}
#include "view/popup.h"
#include "view/popup_constraint.h"
#include "view/size_hints.h"
#include "view/view_internal.h"
// clang-format off
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <drm_fourcc.h>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_inventory.h"
#include "xwayland/wm_icon.h"
#include "xwayland/xwayland.h"

namespace umbriel {
  namespace {
    constexpr Logger kLog("view");

    bool sceneNodeShowsSurface(wlr_scene_node* node, wlr_surface* surface) {
      switch (node->type) {
      case WLR_SCENE_NODE_BUFFER: {
        wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
        wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
        return sceneSurface != nullptr && sceneSurface->surface == surface;
      }
      case WLR_SCENE_NODE_TREE: {
        wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
        wlr_scene_node* child = nullptr;
        wl_list_for_each(child, &tree->children, link) {
          if (sceneNodeShowsSurface(child, surface)) {
            return true;
          }
        }
        return false;
      }
      default:
        return false;
      }
    }

    // Allocates a memfd of `height` rows of `width` 32-bit pixels for an icon observer and lets `fill` write them,
    // row by row without padding.
    template <typename Fill>
    std::optional<View::ExportedIconShm>
    exportIconPixels(uint32_t width, uint32_t height, uint32_t format, const Fill& fill) {
      const size_t rowBytes = static_cast<size_t>(width) * sizeof(uint32_t);
      const bool sizeValid = rowBytes > 0
          && rowBytes <= std::numeric_limits<uint32_t>::max()
          && static_cast<size_t>(height) <= std::numeric_limits<size_t>::max() / rowBytes;
      if (!sizeValid) {
        return std::nullopt;
      }
      const size_t totalBytes = rowBytes * static_cast<size_t>(height);
      const int fd = memfd_create("umbriel-toplevel-icon", MFD_CLOEXEC);
      if (fd < 0) {
        return std::nullopt;
      }
      if (ftruncate(fd, static_cast<off_t>(totalBytes)) != 0) {
        ::close(fd);
        return std::nullopt;
      }
      void* mapped = mmap(nullptr, totalBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      if (mapped == MAP_FAILED) {
        ::close(fd);
        return std::nullopt;
      }
      fill(std::span<uint32_t>(static_cast<uint32_t*>(mapped), totalBytes / sizeof(uint32_t)));
      munmap(mapped, totalBytes);
      return View::ExportedIconShm{
          .fd = fd,
          .width = width,
          .height = height,
          .stride = static_cast<uint32_t>(rowBytes),
          .format = format,
      };
    }
  } // namespace

  namespace view_detail {
    void removeListener(wl_listener& listener) {
      if (listener.link.next != nullptr) {
        wl_list_remove(&listener.link);
        listener.link = {};
      }
    }

    wlr_scene_node* toplevelSurfaceTreeNode(wlr_scene_tree* xdgTree, wlr_surface* mainSurface) {
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &xdgTree->children, link) {
        if (child->type == WLR_SCENE_NODE_TREE && sceneNodeShowsSurface(child, mainSurface)) {
          return child;
        }
      }
      return nullptr;
    }

    WorkspaceGroup* windowRuleWorkspaceGroup(
        Server& server, const ResolvedWindowRule& rule, WorkspaceGroup* fallback, RuleWorkspace missing
    ) {
      if (rule.defaultWorkspace) {
        if (const auto* name = std::get_if<WorkspaceName>(&*rule.defaultWorkspace)) {
          if (Workspace* existing = server.workspaceInventory().findByName(name->value);
              existing != nullptr && existing->attached()) {
            return existing->onPoweredOutput() ? existing->group() : fallback;
          }
          Output* preferred = fallback != nullptr ? fallback->output() : server.outputs().preferred();
          if (rule.defaultOutput) {
            if (Output* explicitOut = server.outputs().named(*rule.defaultOutput)) {
              preferred = explicitOut;
            }
          }
          if (const auto plan = server.workspaceInventory().planCreation(name->value, false, preferred)) {
            if (missing == RuleWorkspace::Predict) {
              return plan->targetOutput->workspaceGroup();
            }
            if (const auto materialized = server.workspaceInventory().materialize(*plan);
                materialized && (*materialized)->attached()) {
              return (*materialized)->group();
            }
          }
          if (rule.defaultOutput) {
            if (Output* output = server.outputs().named(*rule.defaultOutput); output != nullptr) {
              return output->workspaceGroup();
            }
          }
          return fallback;
        }
      }
      Output* targetOutput = nullptr;
      if (rule.defaultOutput) {
        targetOutput = server.outputs().named(*rule.defaultOutput);
      } else if (rule.defaultWorkspace) {
        const OutputRule* owner = nullptr;
        if (const auto* position = std::get_if<WorkspaceIndex>(&*rule.defaultWorkspace)) {
          owner = uniqueFixedWorkspaceOwner(config(), position->value - 1);
        }
        if (owner != nullptr) {
          targetOutput = server.outputs().named(owner->name);
        }
      }
      return targetOutput != nullptr && targetOutput->workspaceGroup() != nullptr ? targetOutput->workspaceGroup()
                                                                                  : fallback;
    }

    Workspace* windowRuleWorkspace(WorkspaceGroup* group, const ResolvedWindowRule& rule) {
      if (group == nullptr) {
        return nullptr;
      }
      Workspace* target = group->active();
      if (rule.defaultWorkspace) {
        Workspace* ruleTarget = nullptr;
        if (const auto* position = std::get_if<WorkspaceIndex>(&*rule.defaultWorkspace)) {
          ruleTarget = group->workspaceAtClamped(position->value - 1);
        } else if (const auto* name = std::get_if<WorkspaceName>(&*rule.defaultWorkspace)) {
          if (Workspace* existing = group->server()->workspaceInventory().findByName(name->value);
              existing != nullptr && existing->group() == group) {
            ruleTarget = existing;
          }
        }
        if (ruleTarget != nullptr) {
          target = ruleTarget;
        }
      }
      return target;
    }
  } // namespace view_detail

  using view_detail::removeListener;
  using view_detail::windowRuleWorkspace;
  using view_detail::windowRuleWorkspaceGroup;

  View::View(Server& server, wlr_xdg_toplevel* toplevel)
      : SceneNode(SceneNodeKind::View), m_server(&server), m_toplevel(toplevel) {
    if (const wlr_security_context_v1_state* context =
            server.clientSecurityContext(wl_resource_get_client(toplevel->resource));
        context != nullptr) {
      m_sandboxEngine = ruleText(context->sandbox_engine);
    }
    initCommon();
  }

  View::View(Server& server, wlr_xwayland_surface* xsurface)
      : SceneNode(SceneNodeKind::View), m_server(&server), m_xsurface(xsurface),
        m_xRequested{.width = xsurface->width, .height = xsurface->height} {
    initCommon();
  }

  void View::initCommon() {
    pixman_region32_init(&m_clientBlurRegion);
    wlr_surface* surface = rootSurface();
    m_server->animations().add(this);
    // Register map/unmap listeners BEFORE creating the scene tree so our handlers fire before wlroots' internal unmap
    // handler disables the surface subtree (needed for close-animation buffer snapshot).
    m_map.notify = onMap;
    wl_signal_add(&surface->events.map, &m_map);
    m_unmap.notify = onUnmap;
    wl_signal_add(&surface->events.unmap, &m_unmap);
    m_rootSurfaceDestroy.notify = onRootSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &m_rootSurfaceDestroy);

    m_sceneTree = wlr_scene_tree_create(m_server->sceneRoots().tree(SceneRoot::Windows));
    (void)umbrielfx_scene_node_set_capture_excluded(&m_sceneTree->node, false);
    m_decoration.createShadow(m_sceneTree);
    // The content tree's direct child is the root surface's subsurface tree for both roles; the effect and clip paths
    // find the surface there.
    if (m_toplevel != nullptr) {
      m_contentTree = wlr_scene_xdg_surface_create(m_sceneTree, m_toplevel->base);
      m_toplevel->base->data = m_contentTree;
    } else {
      m_contentTree = wlr_scene_tree_create(m_sceneTree);
      wlr_scene_subsurface_tree_create(m_contentTree, surface);
      m_xsurface->data = m_contentTree;
    }
    // Both carry the tag: popups and constraints find the view through the role's `data`, layer walks through the
    // frame.
    m_sceneTree->node.data = sceneNodeData(this);
    m_contentTree->node.data = sceneNodeData(this);
    wlr_scene_node_set_enabled(&m_sceneTree->node, false);
    m_presentation.createBackdrop(m_contentTree);
    m_attachmentTree = wlr_scene_tree_create(m_sceneTree);

    // A scene-node capture uses the node's scene as its render source. Keep a
    // second scene containing only the client surfaces so transparency cannot
    // reveal the wallpaper, another window, or compositor effects.
    m_captureScene = wlr_scene_create();
    if (m_captureScene != nullptr) {
      if (ColorManager* colorManager = m_server->colorManager();
          colorManager != nullptr && !colorManager->registerScene(m_captureScene)) {
        kLog.error("failed to register window capture color resolver");
        wlr_scene_node_destroy(&m_captureScene->tree.node);
        m_captureScene = nullptr;
      }
    }
    if (m_captureScene != nullptr) {
      m_captureScene->restack_xwayland_surfaces = false;
      if (m_toplevel != nullptr) {
        wlr_scene_xdg_surface_create(&m_captureScene->tree, m_toplevel->base);
      } else {
        wlr_scene_subsurface_tree_create(&m_captureScene->tree, surface);
      }
    }
    if (m_xsurface != nullptr) {
      // Until the first configure places it, the window is drawn at the scale of the output its X position is on.
      applyXwaylandScale(m_server->xwayland()->outputs().regionAtX(m_xsurface->x, m_xsurface->y).scale);
    }
    notifyOutputScale();

    // The surface watcher must run before the general commit handler so a
    // newly committed content type participates in initial window rules.
    watchViewSurfaceTree(surface);
    m_commit.notify = onCommit;
    wl_signal_add(&surface->events.commit, &m_commit);

    m_requestMove.notify = onRequestMove;
    m_requestResize.notify = onRequestResize;
    m_requestMaximize.notify = onRequestMaximize;
    m_requestMinimize.notify = onRequestMinimize;
    m_requestFullscreen.notify = onRequestFullscreen;
    m_setParent.notify = onSetParent;
    m_setTitle.notify = onSetTitle;
    m_setAppId.notify = onSetAppId;
    if (m_toplevel != nullptr) {
      m_configure.notify = onConfigure;
      wl_signal_add(&m_toplevel->base->events.configure, &m_configure);
      m_destroy.notify = onDestroy;
      wl_signal_add(&m_toplevel->events.destroy, &m_destroy);
      wl_signal_add(&m_toplevel->events.request_move, &m_requestMove);
      wl_signal_add(&m_toplevel->events.request_resize, &m_requestResize);
      wl_signal_add(&m_toplevel->events.request_maximize, &m_requestMaximize);
      wl_signal_add(&m_toplevel->events.request_minimize, &m_requestMinimize);
      wl_signal_add(&m_toplevel->events.request_fullscreen, &m_requestFullscreen);
      wl_signal_add(&m_toplevel->events.set_parent, &m_setParent);
      wl_signal_add(&m_toplevel->events.set_title, &m_setTitle);
      wl_signal_add(&m_toplevel->events.set_app_id, &m_setAppId);
      // wlroots prepares the first capabilities event before exposing the toplevel. Adjust that pending event directly,
      // because the public setter schedules a configure and the surface is not initialized until its initial commit.
      m_toplevel->scheduled.wm_capabilities &= ~WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;
    } else {
      // The X11 window's owner tears the view down through roleDestroyed() when the surface dissociates.
      wl_signal_add(&m_xsurface->events.request_move, &m_requestMove);
      wl_signal_add(&m_xsurface->events.request_resize, &m_requestResize);
      wl_signal_add(&m_xsurface->events.request_maximize, &m_requestMaximize);
      wl_signal_add(&m_xsurface->events.request_minimize, &m_requestMinimize);
      wl_signal_add(&m_xsurface->events.request_fullscreen, &m_requestFullscreen);
      wl_signal_add(&m_xsurface->events.set_parent, &m_setParent);
      wl_signal_add(&m_xsurface->events.set_title, &m_setTitle);
      wl_signal_add(&m_xsurface->events.set_class, &m_setAppId);
      m_xRequestConfigure.notify = onXwaylandRequestConfigure;
      wl_signal_add(&m_xsurface->events.request_configure, &m_xRequestConfigure);
      m_xRequestActivate.notify = onXwaylandRequestActivate;
      wl_signal_add(&m_xsurface->events.request_activate, &m_xRequestActivate);
      m_xSetHints.notify = onXwaylandSetHints;
      wl_signal_add(&m_xsurface->events.set_hints, &m_xSetHints);
      m_xRequestDemandsAttention.notify = onXwaylandRequestDemandsAttention;
      wl_signal_add(&m_xsurface->events.request_demands_attention, &m_xRequestDemandsAttention);
      m_setDecorations.notify = onSetDecorations;
      wl_signal_add(&m_xsurface->events.set_decorations, &m_setDecorations);
      m_xShapeChanged.notify = onXwaylandShapeChanged;
      wl_signal_add(m_server->xwayland()->shapeChanged(), &m_xShapeChanged);
      m_xFrameExtentsChanged.notify = onXwaylandFrameExtentsChanged;
      wl_signal_add(m_server->xwayland()->frameExtentsChanged(), &m_xFrameExtentsChanged);
      syncXwaylandShape();
      m_xSetOpacity.notify = onXwaylandSetOpacity;
      wl_signal_add(&m_xsurface->events.set_opacity, &m_xSetOpacity);
      syncXwaylandOpacity();
      m_xSetIcon.notify = onXwaylandSetIcon;
      wl_signal_add(&m_xsurface->events.set_icon, &m_xSetIcon);
      syncXwaylandIcon();
    }

    if (wlr_foreign_toplevel_manager_v1* manager = m_server->foreignToplevelManager()) {
      m_foreign = wlr_foreign_toplevel_handle_v1_create(manager);
      if (m_foreign != nullptr) {
        m_foreign->data = this;
        m_foreignActivate.notify = onForeignActivate;
        wl_signal_add(&m_foreign->events.request_activate, &m_foreignActivate);
        m_foreignClose.notify = onForeignClose;
        wl_signal_add(&m_foreign->events.request_close, &m_foreignClose);
        m_foreignMinimize.notify = onForeignMinimize;
        wl_signal_add(&m_foreign->events.request_minimize, &m_foreignMinimize);
        m_foreignSetRectangle.notify = onForeignSetRectangle;
        wl_signal_add(&m_foreign->events.set_rectangle, &m_foreignSetRectangle);
        m_foreignDestroy.notify = onForeignDestroy;
        wl_signal_add(&m_foreign->events.destroy, &m_foreignDestroy);
        updateForeignIdentity();
        updateForeignState();
      }
    }

    if (wlr_ext_foreign_toplevel_list_v1* list = m_server->extForeignToplevelList()) {
      const wlr_ext_foreign_toplevel_handle_v1_state state = {
          .title = title(),
          .app_id = appId(),
      };
      m_extForeign = wlr_ext_foreign_toplevel_handle_v1_create(list, &state);
      if (m_extForeign != nullptr) {
        m_extForeign->data = this;
        m_extForeignDestroy.notify = onExtForeignDestroy;
        wl_signal_add(&m_extForeign->events.destroy, &m_extForeignDestroy);
      }
    }
  }

  View::~View() {
    if (m_xdgIcon != nullptr) {
      wlr_xdg_toplevel_icon_v1_unref(m_xdgIcon);
      m_xdgIcon = nullptr;
    }
    if (m_pendingXdgIcon != nullptr) {
      wlr_xdg_toplevel_icon_v1_unref(m_pendingXdgIcon);
      m_pendingXdgIcon = nullptr;
    }
    pixman_region32_fini(&m_clientBlurRegion);
    clearLaunchPlacement(true, true);
    if (m_effectSelectionIdle != nullptr) {
      wl_event_source_remove(m_effectSelectionIdle);
      m_effectSelectionIdle = nullptr;
    }
    if (m_acceptClientMaximizeIdle != nullptr) {
      wl_event_source_remove(m_acceptClientMaximizeIdle);
      m_acceptClientMaximizeIdle = nullptr;
    }
    m_server->animations().remove(this);
    m_effects.detach();
    clearViewSurfaceWatches();
    releaseDialog();
    // Teardown follows the registry's order, so either end of an attachment can go first.
    if (attached()) {
      unlinkAttachment();
    }
    for (View* attachment : m_attachments) {
      attachment->m_attachedTo = nullptr;
      wlr_scene_node_reparent(&attachment->m_sceneTree->node, m_server->sceneRoots().tree(SceneRoot::Windows));
    }
    m_attachments.clear();
    setWorkspace(nullptr);
    // A view deleted while its role lives on (server teardown) must not leave the role pointing at freed scene nodes.
    if (m_map.link.next != nullptr) {
      if (m_toplevel != nullptr) {
        forEachPopupSurface(
            [](wlr_surface* surface, int, int, void*) {
              if (Popup* popup = Popup::fromSurface(surface)) {
                popup->forgetBlur();
              }
            },
            nullptr
        );
        m_toplevel->base->data = nullptr;
      } else {
        m_xsurface->data = nullptr;
      }
    }
    for (wl_listener* listener :
         {&m_map,
          &m_unmap,
          &m_commit,
          &m_configure,
          &m_destroy,
          &m_requestMove,
          &m_requestResize,
          &m_requestMaximize,
          &m_requestMinimize,
          &m_requestFullscreen,
          &m_setParent,
          &m_setTitle,
          &m_setAppId,
          &m_xRequestConfigure,
          &m_xRequestActivate,
          &m_xSetHints,
          &m_xRequestDemandsAttention,
          &m_xShapeChanged,
          &m_xFrameExtentsChanged,
          &m_xSetOpacity,
          &m_xSetIcon,
          &m_setDecorations}) {
      removeListener(*listener);
    }
    if (m_rootSurfaceDestroy.link.next != nullptr) {
      wl_list_remove(&m_rootSurfaceDestroy.link);
      m_rootSurfaceDestroy.link.next = nullptr;
      m_rootSurfaceDestroy.link.prev = nullptr;
    }
    clearMinimizeRectangle();
    if (m_foreign != nullptr) {
      leaveForeignOutput();
      wlr_foreign_toplevel_handle_v1_destroy(m_foreign);
      m_foreign = nullptr;
    }
    if (m_extForeign != nullptr) {
      wl_list_remove(&m_extForeignDestroy.link);
      wlr_ext_foreign_toplevel_handle_v1_destroy(m_extForeign);
      m_extForeign = nullptr;
    }
    clearCaptureSources();
    if (m_captureScene != nullptr) {
      wlr_scene_node_destroy(&m_captureScene->tree.node);
      m_captureScene = nullptr;
    }
    if (m_sceneTree != nullptr) {
      // The attachment's nodes hang under the frame: release them first so their owner never destroys a freed node.
      m_chromeAttachment.reset();
      m_ssdFrame.reset();
      m_decoration.poolShadow(m_sceneTree, nullptr, 0, 0, false);
      wlr_scene_node_destroy(&m_sceneTree->node);
      m_sceneTree = nullptr;
    }
  }

  wlr_scene_tree* View::captureTree() const { return m_captureScene != nullptr ? &m_captureScene->tree : nullptr; }

  void View::moveToWorkspace(Workspace* workspace, bool attachToLayout) {
    moveToWorkspace(workspace, attachToLayout, LayoutAttachOrigin::ExistingView);
  }

  void View::moveToWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin) {
    const bool wasDisplaced = m_displacedHome.has_value();
    m_displacedHome.reset();
    setWorkspace(workspace, attachToLayout, origin);
    if (wasDisplaced) {
      m_server->workspaceDisplacement().scheduleRestore();
    }
  }

  void View::setWorkspace(Workspace* workspace, bool attachToLayout) {
    setWorkspace(workspace, attachToLayout, LayoutAttachOrigin::ExistingView);
  }

  void View::setWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin) {
    assert(!attached());
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager(); workspace != nullptr
        && scratchpad != nullptr
        && scratchpad->contains(this)
        && workspace != scratchpad->workspaceOf(scratchpad->nameFor(this))) {
      return;
    }
    // Only ScratchpadManager puts a window into a scratchpad's workspace, after recording its membership.
    assert(
        workspace == nullptr
        || !workspace->scratchpad()
        || (m_server->scratchpadManager() != nullptr && m_server->scratchpadManager()->contains(this))
    );
    // A pinned window belongs to its output and always joins that output's active workspace. Reconciliation may still
    // name a workspace it is deactivating as the group's active one; only a workspace that is really active qualifies.
    if (m_pinned && workspace != nullptr && !workspace->active() && workspace->group() != nullptr) {
      if (Workspace* active = workspace->group()->active(); active != nullptr && active->active()) {
        workspace = active;
      }
    }
    if (!m_displacedHome && !m_pinned && workspace != nullptr && workspace->displacedWorkspace()) {
      m_displacedHome = DisplacedHome::at(workspace->displacedWorkspace());
      m_server->workspaceDisplacement().scheduleRestore();
    }
    if (m_workspace == workspace) {
      return;
    }
    resetResizePhysics();
    if (workspace == nullptr || workspace->layoutMode() != LayoutMode::Stacking) {
      clearRegionState();
    }
    Output* previousOutput =
        m_workspace != nullptr && m_workspace->group() != nullptr ? m_workspace->group()->output() : nullptr;
    if (m_workspace != nullptr) {
      Workspace* previous = m_workspace;
      const bool sameGroup = workspace != nullptr && workspace->group() == previous->group();
      releaseColumnWideAloneEffect();
      m_workspace = nullptr;
      // Keep an empty destination alive until this view has been attached.
      // addView() reconciles the group after the transfer is complete.
      previous->removeView(this, !sameGroup);
    }
    m_workspace = workspace;
    if (m_workspace != nullptr) {
      m_workspace->addView(this, attachToLayout, origin);
    } else {
      // A pinned view normally hangs below an output-owned clipping root. Park its frame on the server-owned pinned
      // root before the last output is destroyed, then addView() can rehome it when an output returns. Leaving it under
      // the dying output frees nodes that the live View still owns.
      if (m_pinned) {
        setSceneParent(m_server->sceneRoots().tree(SceneRoot::Pinned));
      }
      setOnActiveWorkspace(true);
      refreshStateRuleEffects();
    }
    notifyOutputScale();
    if (m_mapped
        && !m_tiled
        && m_workspace != nullptr
        && (m_pendingFloatingWidthPx
            || m_pendingFloatingHeightPx
            || m_pendingFloatingWidth
            || m_pendingFloatingHeight
            || m_pendingFloatingPosition)) {
      auto [width, height] = floatingSize();
      const wlr_box usable = floatingUsableArea();
      const SizeHints hints = sizeHints();
      if (m_pendingFloatingWidthPx) {
        width = clampWidth(*m_pendingFloatingWidthPx, hints);
        m_pendingFloatingWidthPx.reset();
        m_pendingFloatingWidth.reset();
      } else if (m_pendingFloatingWidth && usable.width > 0) {
        width = clampWidth(
            floatingFractionSize(*m_pendingFloatingWidth, usable.width, 2 * m_decoration.totalBorderWidth()), hints
        );
        m_pendingFloatingWidth.reset();
      }
      if (m_pendingFloatingHeightPx) {
        height = clampHeight(*m_pendingFloatingHeightPx, hints);
        m_pendingFloatingHeightPx.reset();
        m_pendingFloatingHeight.reset();
      } else if (m_pendingFloatingHeight && usable.height > 0) {
        height = clampHeight(
            floatingFractionSize(
                *m_pendingFloatingHeight, usable.height, 2 * m_decoration.totalBorderWidth() + titleBarHeight()
            ),
            hints
        );
        m_pendingFloatingHeight.reset();
      }
      if (width > 0 && height > 0 && (scheduledSize().width != width || scheduledSize().height != height)) {
        requestFloatingSize(width, height);
        beginResizeAnimation(width, height);
      }
      if (m_pendingFloatingPosition) {
        if (const auto positioned = getFloatingPosition(usable, m_pendingFloatingPosition, std::array{width, height})) {
          animateTo(positioned->x, positioned->y);
          m_floating.rememberPositionFraction(*positioned, usable);
          m_pendingFloatingPosition.reset();
        }
      }
    }
    if (m_mapped) {
      if (m_workspace != nullptr) {
        enterForeignOutput();
      } else {
        // An unassigned view has no output to advertise. In particular, the preferred output may be the one currently
        // being destroyed, and foreign-toplevel output membership installs a bind listener that must be gone before
        // wlr_output_finish completes.
        leaveForeignOutput();
      }
    }
    if (m_mapped) {
      m_server->scheduleIpcWindowsEvent();
      syncMinimizeEligibility();
      if (previousOutput != nullptr) {
        previousOutput->updateVrr();
        previousOutput->updateHdr();
      }
      if (m_workspace != nullptr && m_workspace->group() != nullptr) {
        Output* output = m_workspace->group()->output();
        output->updateVrr();
        output->updateHdr();
      }
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewWorkspaceChanged(this);
    }
  }

  View::DisplacedHome View::DisplacedHome::at(std::shared_ptr<const DisplacedWorkspace> origin) {
    DisplacedHome home;
    home.outputName = origin->outputName;
    home.workspaceName = origin->workspaceName;
    home.workspaceIndex = origin->workspaceIndex;
    home.workspaceNamed = origin->workspaceNamed;
    home.layoutModeOverride = origin->layoutModeOverride;
    home.configGeneration = origin->configGeneration;
    home.workspaceOrigin = std::move(origin);
    return home;
  }

  bool View::attachOrphan() {
    const bool wasFloating = floating();
    const bool wasPositioned = m_positioned;
    const ResolvedWindowRule rule = resolvedRules();
    if (!attachToAvailableWorkspace(rule, LayoutAttachOrigin::ExistingView)) {
      return false;
    }
    if (wasFloating) {
      if (wasPositioned) {
        restoreFloatingPosition(false);
      } else {
        placeInUsableArea(rule.defaultPosition);
      }
      if (m_workspace != nullptr) {
        m_workspace->syncViewPresentation(this);
      }
    }
    return true;
  }

  bool View::attachToAvailableWorkspace(const ResolvedWindowRule& rule, LayoutAttachOrigin origin) {
    Output* preferred = preferredOpeningOutput(rule);
    WorkspaceGroup* preferredGroup = preferred != nullptr ? preferred->workspaceGroup() : nullptr;
    WorkspaceGroup* targetGroup = windowRuleWorkspaceGroup(*m_server, rule, preferredGroup);
    Workspace* target = windowRuleWorkspace(targetGroup, rule);
    if (target == nullptr) {
      return false;
    }
    setWorkspace(target, false, origin);
    if (m_workspace != target) {
      return false;
    }
    if (origin == LayoutAttachOrigin::OpeningView && !rule.defaultScratchpad) {
      registerOpeningAloneColumn();
    }
    target->layoutAttach(this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, origin);
    return true;
  }

  bool View::assignLaunchOrigin(
      std::string_view token, std::shared_ptr<WorkspaceLaunchAnchor> workspace, uint32_t timeoutMsec,
      std::string_view scratchpad, bool floating
  ) {
    Workspace* target = workspace != nullptr ? workspace->workspace : nullptr;
    if (token.empty()
        || target == nullptr
        || m_mapped
        || m_hasEverMapped
        || m_launchPlacementPending
        || m_launchToken.has_value()) {
      return false;
    }
    wl_event_source* timer = nullptr;
    if (timeoutMsec > 0) {
      timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onLaunchPlacementTimeout, this);
      if (timer == nullptr || wl_event_source_timer_update(timer, static_cast<int>(timeoutMsec)) < 0) {
        if (timer != nullptr) {
          wl_event_source_remove(timer);
        }
        return false;
      }
    }
    m_launchWorkspace = std::move(workspace);
    ++m_launchWorkspace->pendingViews;
    m_launchScratchpad = scratchpad;
    m_launchFloating = floating;
    m_launchToken = token;
    m_launchWorkspaceId = target->id();
    m_launchPlacementPending = true;
    m_launchPlacementTimer = timer;
    if (target->group() != nullptr) {
      target->group()->restoreLaunchWorkspace(*target);
    }
    return true;
  }

  bool View::consumeLaunchActivation(std::string_view token) {
    if (!m_launchToken || *m_launchToken != token) {
      return false;
    }
    if (m_hasEverMapped && !m_mapped) {
      m_launchToken.reset();
      return false;
    }
    m_launchToken.reset();
    return true;
  }

  bool View::cancelLaunchOrigin(std::string_view token) {
    if (!m_launchToken || *m_launchToken != token) {
      return false;
    }
    clearLaunchPlacement(true, true);
    return true;
  }

  void View::clearLaunchPlacement(bool reconcile, bool clearToken) {
    Workspace* workspace = m_launchWorkspace != nullptr ? m_launchWorkspace->workspace : nullptr;
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    if (m_launchPlacementTimer != nullptr) {
      wl_event_source_remove(m_launchPlacementTimer);
      m_launchPlacementTimer = nullptr;
    }
    if (m_launchWorkspace != nullptr && m_launchPlacementPending) {
      --m_launchWorkspace->pendingViews;
    }
    m_launchWorkspace.reset();
    m_launchScratchpad.clear();
    m_launchFloating = false;
    m_launchPlacementPending = false;
    m_launchWorkspaceId.clear();
    if (clearToken) {
      m_launchToken.reset();
    }
    if (reconcile && group != nullptr && !m_server->stopping()) {
      group->reconcileDynamic();
    }
  }

  void View::detachWorkspace() {
    m_workspace = nullptr;
    if (!m_hasEverMapped && m_launchPlacementPending) {
      clearLaunchPlacement(true, true);
    }
    m_openingScale = 1.0;
    m_openingSlide = 0;
    setOnActiveWorkspace(true);
  }

  void View::setOnActiveWorkspace(bool active) {
    if (m_pinned) {
      return;
    }
    if (m_onActiveWorkspace == active) {
      return;
    }
    m_onActiveWorkspace = active;
    if (!active) {
      resetResizePhysics();
      // The deferral only protects visible displaced pixels. A view parked under
      // the shared drag tree cannot travel or hide with its workspace, so land it
      // before the workspace stops presenting it.
      flushReleaseRehome();
    }
    // A hidden tab or a minimized window stays hidden when its workspace comes back.
    // A window the drag tree presents belongs to it, not to the workspace it was
    // carried out of, so leave its node and shadow exactly as the drag set them.
    const bool shown = active && m_mapped && !m_tabHidden && !m_minimized;
    if (!dragPresentationOwnsVisibility()) {
      if (m_sceneTree != nullptr) {
        wlr_scene_node_set_enabled(&m_sceneTree->node, shown);
      }
      m_decoration.setShadowEnabled(shown);
    }
    m_server->scheduleSuspensionSync();
    if (!m_mapped) {
      return;
    }
    // The IPC window listing reports visibility.
    m_server->scheduleIpcWindowsEvent();
    if (active) {
      enterForeignOutput();
    } else {
      // Output membership tracks the physical monitor, not the active workspace: a window on another workspace is still
      // on its output. Leaving the output here would make foreign-toplevel clients drop the window from their task
      // lists. Workspace-less overlays leave here, then their owner can
      // explicitly advertise a retained output assignment.
      if (m_workspace == nullptr) {
        leaveForeignOutput();
      }
      setForeignActivated(false);
      setBorderFocused(false);
    }
    if (Output* output = currentOutput()) {
      output->updateHdr();
    }
  }

  void View::setTabHidden(bool hidden) {
    if (m_tabHidden == hidden) {
      return;
    }
    m_tabHidden = hidden;
    if (m_sceneTree != nullptr) {
      // A revealed tab shows exactly when its workspace does.
      setNodeEnabled(!hidden && m_mapped && m_onActiveWorkspace);
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPresentationChanged(this);
    }
    m_server->scheduleIpcWindowsEvent();
  }

  void View::setLayoutCovered(bool covered) {
    if (m_layoutCovered == covered) {
      return;
    }
    m_layoutCovered = covered;
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPresentationChanged(this);
    }
    m_server->scheduleIpcWindowsEvent();
  }

  bool View::dragPresented() const {
    if (const Cursor* cursor = m_server->cursor(); cursor != nullptr && cursor->isDraggingView(this)) {
      return true;
    }
    // A released sheet is presented here only while its spring is displaced: a
    // settled node that has not been re-homed yet is resting, not presented.
    return m_sceneTree != nullptr
        && m_sceneTree->node.parent == m_server->sceneRoots().tree(SceneRoot::Drag)
        && dragSheetDisplaced();
  }

  bool View::dragPresentationOwnsVisibility() const {
    // A dragged window carries its transient children into the drag tree, and the
    // ride outlives the grab until the spring settles, so both phases present the
    // subtree. Membership in the drag tree alone does not: a settled draw must be
    // free to follow its parent home.
    for (const View* view = this; view != nullptr; view = view->transientParent()) {
      if (view->dragPresented()) {
        return true;
      }
    }
    return false;
  }

  void View::setNodeEnabled(bool enabled) {
    // A minimize fade keeps the node drawn until it lands.
    enabled = enabled && (!presentationSuppressed() || m_minimizeFade);
    wlr_scene_node_set_enabled(&m_sceneTree->node, enabled);
    m_decoration.setShadowEnabled(enabled);
    m_server->updateIdleInhibit();
    m_server->scheduleSuspensionSync();
  }

  void View::raiseToTop() {
    View* self = this;
    raiseInOrder(std::span(&self, 1));
  }

  void View::raiseInOrder(std::span<View* const> views) {
    std::vector<wlr_scene_node*> frames;
    for (View* view : views) {
      View* root = view;
      for (int depth = 0; depth < 16; ++depth) {
        View* parent = root->transientParent();
        if (parent == nullptr) {
          break;
        }
        root = parent;
      }
      root->collectTransientTree(frames);
    }
    // Raising each frame in turn would briefly lift a window over the ones it ends below. Xwayland mirrors every
    // restack, so the X11 window under the pointer would receive crossing events, and a client can end the drag its
    // press started. Only a frame's last raise decides its place, so frames are placed from the top down instead: each
    // one moves only past frames that end below it, and frames already in order stay put.
    std::vector<wlr_scene_node*> placed;
    for (wlr_scene_node* frame : std::views::reverse(frames)) {
      if (std::ranges::contains(placed, frame)) {
        continue;
      }
      // Placement runs downward, so the sibling placed last is the lowest one placed so far.
      const auto above = std::ranges::find(placed.rbegin(), placed.rend(), frame->parent, &wlr_scene_node::parent);
      if (above != placed.rend()) {
        wlr_scene_node_place_below(frame, *above);
      } else {
        wlr_scene_node_raise_to_top(frame);
      }
      placed.push_back(frame);
    }
    for (View* view : views) {
      if (Workspace* home = view->workspace()) {
        home->raiseFloatingLayer();
      }
    }
  }

  View* View::shellParent() const {
    constexpr int kMaxTransientDepth = 16;
    const auto directParent = [](const View* view) -> View* {
      wlr_surface* parentSurface = nullptr;
      if (view->m_toplevel != nullptr) {
        if (view->m_toplevel->parent != nullptr && view->m_toplevel->parent->base != nullptr) {
          parentSurface = view->m_toplevel->parent->base->surface;
        }
      } else if (view->m_xsurface != nullptr && view->m_xsurface->parent != nullptr) {
        parentSurface = view->m_xsurface->parent->surface;
      }
      if (parentSurface == nullptr) {
        return nullptr;
      }
      View* parent = fromSurface(parentSurface);
      if (parent == view || parent == nullptr || !parent->m_mapped) {
        return nullptr;
      }
      return parent;
    };

    View* parent = directParent(this);
    if (parent == nullptr) {
      return nullptr;
    }
    const View* ancestor = parent;
    for (int depth = 0; depth < kMaxTransientDepth; ++depth) {
      ancestor = directParent(ancestor);
      if (ancestor == nullptr) {
        return parent;
      }
      if (ancestor == this) {
        return nullptr;
      }
    }
    return nullptr;
  }

  View* View::transientParent() const {
    if (!m_mapped) {
      return nullptr;
    }
    if (m_attachedTo != nullptr) {
      return m_attachedTo;
    }
    View* parent = shellParent();
    if (parent == nullptr) {
      return nullptr;
    }
    if (m_workspace != nullptr && parent->m_workspace == m_workspace) {
      return parent;
    }
    ScratchpadManager* scratchpad = m_server->scratchpadManager();
    if (scratchpad == nullptr || !scratchpad->contains(this) || !scratchpad->contains(parent)) {
      return nullptr;
    }
    const std::string_view name = scratchpad->nameFor(this);
    return !name.empty() && scratchpad->nameFor(parent) == name ? parent : nullptr;
  }

  bool View::inheritScratchpadFromParent(bool restoreTiled) {
    ScratchpadManager* scratchpad = m_server->scratchpadManager();
    if (!m_mapped
        || scratchpad == nullptr
        || scratchpad->contains(this)
        || m_initialRules.defaultScratchpad
        || m_initialRules.defaultWorkspace
        || m_initialRules.defaultPinned.value_or(false)) {
      return false;
    }
    View* parent = shellParent();
    if (parent == nullptr) {
      return false;
    }
    Workspace* restoreWorkspace = m_workspace;
    Output* restoreOutput = restoreWorkspace != nullptr && restoreWorkspace->group() != nullptr
        ? restoreWorkspace->group()->output()
        : currentOutput();
    return scratchpad->assignFromParent(
        this, parent,
        ScratchpadManager::AutomaticAdmission{
            .restoreOutput = restoreOutput,
            .restoreWorkspace = restoreWorkspace,
            .focusOrigin = scratchpad->outputFor(parent),
            .restoreTiled = restoreTiled,
            .updateRestoreLocation = true,
        }
    );
  }

  bool View::syncTransientSceneParent() {
    if (!m_mapped || m_workspace == nullptr || m_pinned || m_server->cursor()->isDraggingView(this)) {
      return false;
    }
    // A view the live drag presents stays where the drag put it. A focus change re-syncs the previous focus, which
    // would otherwise pull a riding dialog out of the drag tree and into the workspace it was carried out of, where a
    // switch clips it away mid-settle. Once the spring settles the subtree belongs to its home tree again.
    if (m_sceneTree->node.parent == m_server->sceneRoots().tree(SceneRoot::Drag) && dragPresentationOwnsVisibility()) {
      return false;
    }

    wlr_scene_tree* target = homeTree();
    View* parent = transientParent();
    if (parent != nullptr) {
      wlr_scene_tree* parentTree = parent->m_sceneTree->node.parent;
      Output* output = currentOutput();
      const bool inRaisedFloatingLayer = !m_tiled && !scheduledFullscreen() && m_workspace->floatingLayerRaised();
      const bool parentElevated = parentTree == m_server->sceneRoots().tree(SceneRoot::Drag)
          || (parentTree == m_workspace->fullscreenTree() && !inRaisedFloatingLayer)
          || (output != nullptr && parentTree == output->pinnedRoot());
      if (parentElevated) {
        target = parentTree;
      }
    }

    if (m_sceneTree->node.parent == target) {
      return false;
    }
    const bool changedPresentation = applySceneParent(target);
    // A view re-homed into a workspace that is not presenting must not keep
    // drawing from the presentation it just left (an unpinned dialog, say).
    if (m_sceneTree->node.parent == homeTree()
        && !m_workspace->active()
        && !m_workspace->switchTransitionActive()
        && !dragPresentationOwnsVisibility()) {
      setNodeEnabled(false);
    }
    return changedPresentation;
  }

  void View::collectTransientTree(std::vector<wlr_scene_node*>& frames) { walkTransientTree(&frames, 0); }

  void View::walkTransientTree(std::vector<wlr_scene_node*>* frames, int depth) {
    // The re-home walk carries no visit record, so bound it like shellParent(): a declared-parent cycle stops at
    // kMaxTransientDepth instead of recursing forever.
    constexpr int kMaxTransientDepth = 16;
    if (frames == nullptr && depth >= kMaxTransientDepth) {
      return;
    }
    // An attached dialog stacks inside its parent's frame, which its parent's own raise already carried. Only the
    // raise stops there: the re-home still reaches an attached dialog, because the parent's frame can travel between
    // trees without it.
    if (frames != nullptr && (attached() || std::ranges::contains(*frames, &m_sceneTree->node))) {
      return;
    }
    syncTransientSceneParent();
    if (frames != nullptr) {
      frames->push_back(&m_sceneTree->node);
    }

    const auto views = m_server->registry().all();
    for (const auto& view : std::views::reverse(views)) {
      View* child = view.get();
      // Shutdown can restack while views are destroyed, leaving cleared registry entries behind.
      if (child != nullptr && child != this && child->rehomeParent() == this) {
        child->walkTransientTree(frames, depth + 1);
      }
    }
  }

  void View::setInScratchpad(bool scratchpad) {
    if (m_inScratchpad == scratchpad) {
      return;
    }
    m_inScratchpad = scratchpad;
    setBorderFocused(m_borderFocusedState);
    refreshStateRuleEffects();
  }

  bool View::dragSheetDisplaced() const { return m_dragPhysics.active() || m_dragPhysics.grabbed(); }

  bool View::underPinnedRoot() const {
    if (m_sceneTree == nullptr || m_server->sceneRoots().tree(SceneRoot::Pinned) == nullptr) {
      return false;
    }
    for (const wlr_scene_node* node = &m_sceneTree->node; node != nullptr;
         node = node->parent != nullptr ? &node->parent->node : nullptr) {
      if (node == &m_server->sceneRoots().tree(SceneRoot::Pinned)->node) {
        return true;
      }
    }
    return false;
  }

  View* View::rehomeParent() const {
    if (View* parent = transientParent()) {
      return parent;
    }
    // A workspace change can move a dragged parent away from a rider without ending
    // the sequence. The declared parent still anchors the subtree while it rests in
    // the drag tree, so the landing carries the rider out of it. The drag tree is
    // the only presentation that outlives the workspace change: a pinned parent
    // stays put, and the rider hides with the workspace it belongs to.
    if (m_sceneTree == nullptr) {
      return nullptr;
    }
    const bool presented = m_sceneTree->node.parent == m_server->sceneRoots().tree(SceneRoot::Drag);
    return presented ? shellParent() : nullptr;
  }

  void View::setSceneParent(wlr_scene_tree* parent) {
    // A move between presentation trees (the drag tree, a pinned root) re-homes the transient subtree; an ordinary
    // re-parent leaves it alone.
    if (!applySceneParent(parent)) {
      return;
    }
    // Transient children carried by this presentation follow it; the elevation is re-checked once, after the whole
    // subtree has moved, so a child that left the drag tree collapses the elevation only when it was the last one in.
    walkTransientTree(nullptr, 0);
    demoteDragTreeIfIdle();
  }

  bool View::applySceneParent(wlr_scene_tree* parent) {
    // A released sheet stays displaced past its home tree's clip while the spring settles, so the release's re-homes
    // wait for it; a later state change (fullscreen, pin, scratchpad) applies immediately and drops the wait.
    // closeReleaseRehomeWindow() ends the release's say over where the view rests. A tile returns to its tiled layer
    // at once instead, so floating windows stay above it while it settles (drag/tiled_release_stacking).
    const bool returningToTiles = m_workspace != nullptr && parent == m_workspace->viewLayer(true);
    const bool waitingForThisTree = m_pendingHomeParent != nullptr && m_pendingHomeParent == parent;
    const bool displacedInDragTree = parent != m_server->sceneRoots().tree(SceneRoot::Drag)
        && m_sceneTree->node.parent == m_server->sceneRoots().tree(SceneRoot::Drag)
        && dragSheetDisplaced();
    if (!returningToTiles && displacedInDragTree && (m_releaseRehomeArmed || waitingForThisTree)) {
      if (m_releaseRehomeArmed) {
        m_pendingHomeParent = parent;
      }
      return false;
    }
    const wlr_scene_tree* oldParent = m_sceneTree->node.parent;
    const bool wasPresented = oldParent == m_server->sceneRoots().tree(SceneRoot::Drag) || underPinnedRoot();
    m_pendingHomeParent = nullptr;
    m_releaseRehomeArmed = false;

    wlr_scene_node_reparent(&m_sceneTree->node, parent);
    syncShadowPool();
    // Another parent can put the window elsewhere in layout coordinates.
    if (m_xsurface != nullptr && m_mapped && !attached()) {
      syncXwaylandConfigure();
    }
    const wlr_scene_tree* newParent = m_sceneTree->node.parent;
    const bool isPresented = newParent == m_server->sceneRoots().tree(SceneRoot::Drag) || underPinnedRoot();
    // A different presentation tree (the drag tree to a pinned root, say) is a move too, even though the view stays
    // presented; the caller must re-home the subtree.
    return newParent != oldParent && (wasPresented || isPresented);
  }

  void View::closeReleaseRehomeWindow() { m_releaseRehomeArmed = false; }

  void View::flushReleaseRehome() {
    if (m_pendingHomeParent == nullptr) {
      return;
    }
    wlr_scene_tree* target = m_pendingHomeParent;
    m_pendingHomeParent = nullptr;
    m_releaseRehomeArmed = false;
    setSceneParent(target);
  }

  void View::demoteDragTreeIfIdle() {
    // Entering the presentation calls this while the view still rests in the drag tree; its own occupancy is excluded
    // below, so demoting here would undo the raise the drag just applied.
    if (m_sceneTree->node.parent == m_server->sceneRoots().tree(SceneRoot::Drag)) {
      return;
    }
    // The elevation serves the whole drag presentation, not just the departing view: a settling release or an
    // unmapping rider must not demote a drag still in progress. It drops when the last drag-presented view leaves.
    if (!dragTreeOccupied()) {
      m_server->sceneRoots().settleDrag();
    }
  }

  bool View::dragTreeOccupied() const {
    const auto views = m_server->registry().all();
    return std::ranges::any_of(std::views::reverse(views), [this](const auto& view) {
      View* other = view.get();
      // Registry removal precedes node teardown on every path; assert it so a
      // reordering fails here instead of reading a dead node.
      assert(other == nullptr || other->m_sceneTree != nullptr);
      return other != nullptr
          && other != this
          && other->m_sceneTree != nullptr
          && other->m_sceneTree->node.parent == m_server->sceneRoots().tree(SceneRoot::Drag);
    });
  }

  void View::syncShadowPool() {
    wlr_scene_tree* pool = m_workspace != nullptr && m_sceneTree->node.parent == m_workspace->viewLayer(true)
        ? m_workspace->tileShadowLayer()
        : nullptr;
    m_decoration.poolShadow(m_sceneTree, pool, layoutX(), layoutY(), m_sceneTree->node.enabled);
    syncFractionalPresentation();
  }

  void View::setScenePosition(double x, double y, std::optional<int> anchorX, std::optional<int> anchorY) {
    // An attached dialog's frame offset belongs to its parent's layoutAttachments().
    if (attached()) {
      return;
    }
    const int ix = anchorX.value_or(static_cast<int>(std::lround(x)));
    const int iy = anchorY.value_or(static_cast<int>(std::lround(y)));
    m_fractionalX = x - ix;
    m_fractionalY = y - iy;
    m_rigidPresentation = anchorX.has_value() && anchorY.has_value();
    wlr_scene_node_set_position(&m_sceneTree->node, ix, iy);
    m_decoration.setShadowPosition(ix, iy);
    syncFractionalPresentation();
    if (m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
  }

  wlr_fbox View::fractionalPresentedBox() const {
    int lx = 0;
    int ly = 0;
    wlr_scene_node_coords(&m_sceneTree->node, &lx, &ly);
    const wlr_box base{lx, ly, m_presentedBox.width, m_presentedBox.height};
    wlr_fbox box{};
    wlr_scene_node_get_presentation_box(&m_sceneTree->node, &base, &box);
    return box;
  }

  void View::syncFractionalPresentation() {
    double x = attached() ? 0.0 : m_fractionalX;
    double y = attached() ? 0.0 : m_fractionalY;
    bool hasScrollOffset = false;
    const Cursor* cursor = m_server->cursor();
    if (m_tiled && m_workspace != nullptr && (cursor == nullptr || !cursor->isDraggingView(this))) {
      if (const ScrollingLayout* scrolling = m_workspace->scrollingLayout()) {
        const double remainder = scrolling->scrollPresentationOffset();
        if (remainder != 0.0 && scrolling->columnOf(this) >= 0) {
          (m_workspace->scrollingVertical() ? y : x) += remainder;
          hasScrollOffset = true;
        }
      }
    }
    const bool fractionalSize = !presentsCommittedSize();
    const double sx = fractionalSize && m_presentedBox.width > 0 && m_presentation.width() == m_presentedBox.width
        ? std::max(1.0, m_presentation.fractionalWidth()) / m_presentedBox.width
        : 1.0;
    const double sy = fractionalSize && m_presentedBox.height > 0 && m_presentation.height() == m_presentedBox.height
        ? std::max(1.0, m_presentation.fractionalHeight()) / m_presentedBox.height
        : 1.0;
    const bool rigid = (sx == 1.0 && sy == 1.0)
        && (m_rigidPresentation || (m_fractionalX == 0.0 && m_fractionalY == 0.0 && hasScrollOffset));
    const bool nodeOk = rigid ? wlr_scene_node_set_fractional_translation(&m_sceneTree->node, x, y)
                              : wlr_scene_node_set_fractional_transform(&m_sceneTree->node, x, y, sx, sy);
    if (!nodeOk || !m_decoration.setShadowFractionalTransform(x, y, sx, sy, rigid)) {
      kLog.error("failed to store fractional presentation");
    }
  }

  int View::layoutX() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutX() + m_sceneTree->node.x : m_sceneTree->node.x;
  }

  int View::layoutY() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutY() + m_sceneTree->node.y : m_sceneTree->node.y;
  }

  int View::layoutTargetX() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutTargetX() + m_sceneTree->node.x
                                   : static_cast<int>(std::lround(m_posX.target()));
  }

  int View::layoutTargetY() const {
    return m_attachedTo != nullptr ? m_attachedTo->layoutTargetY() + m_sceneTree->node.y
                                   : static_cast<int>(std::lround(m_posY.target()));
  }

  void View::applySeatFocus(bool withKeyboard, bool raise) {
    // Mechanism only. Policy lives in FocusManager::focusView; do not call directly
    // from input/event code.
    if ((!m_onActiveWorkspace && !m_pinned) || !acceptsKeyboardFocus()) {
      return;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    wlr_surface* surface = rootSurface();
    // Always clear other views first: the previous seat surface may be a layer, so
    // deactivating only that surface can leave another window's focus border on.
    m_server->focus().deactivateViews(this);

    if (raise) {
      raiseToTop();
    }
    if (!scheduledActivated()) {
      setActivatedState(true);
    } else {
      reclaimXwaylandFocus();
    }
    setBorderFocused(true);
    setForeignActivated(true);

    if (!withKeyboard) {
      return;
    }

    // Re-focusing the popup's owning toplevel must preserve its active XDG
    // keyboard grab. Ending that grab tells wlroots to dismiss the popup.
    if (seat->keyboard_state.focused_surface == surface) {
      return;
    }

    // A popup can still own wlroots' keyboard grab when its dismissing click
    // reaches another view. Let that click transfer the seat immediately
    // instead of losing the enter to a popup that is about to disappear. A
    // data-device drag is different: it deliberately owns the grab until the
    // initiating button is released, and FocusManager replays the selected
    // view when that happens.
    if (seat->drag == nullptr && wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
    }
    m_server->keyboards().notifyEnter(surface);
  }

  void View::scheduleFrame() {
    if (Output* output = currentOutput()) {
      wlr_output_schedule_frame(output->wlr());
    }
  }

  bool View::layoutFullscreen() const { return scheduledFullscreen(); }

  pid_t View::pid() const {
    if (m_xsurface != nullptr) {
      return m_xsurface->pid > 0 ? m_xsurface->pid : -1;
    }
    return surfaceClientPid(rootSurface());
  }

  int View::onLaunchPlacementTimeout(void* data) {
    auto* self = static_cast<View*>(data);
    self->clearLaunchPlacement(true, true);
    return 0;
  }

  void View::onSetTitle(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_setTitle);
    self->handleSetTitle();
  }

  void View::onSetAppId(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_setAppId);
    self->handleSetAppId();
  }

  wlr_box View::targetBox() const {
    // A window that mapped in this same dispatch has its arrange still pending, so its slot is missing or stale.
    const bool inLayout = m_workspace != nullptr && m_workspace->layout().columnOf(this) >= 0;
    if (inLayout) {
      m_workspace->flushArrange();
      if (const wlr_box box = m_workspace->scrolledTargetBox(this); box.width > 0 && box.height > 0) {
        return box;
      }
    }
    if (scheduledFullscreen()) {
      // Fullscreen takes the output's size; the strip still places a tiled one at its column.
      const wlr_box area = fullscreenArea();
      return {layoutTargetX(), layoutTargetY(), area.width, area.height};
    }
    // A float's scheduled size is the one a maximize or resize is taking it to, and the client's own once it settled.
    const wlr_box& geometry = geometryBox();
    const int width = scheduledSize().width > 0 ? scheduledSize().width : geometry.width;
    const int height = scheduledSize().height > 0 ? scheduledSize().height : geometry.height;
    return {layoutTargetX(), layoutTargetY(), width, height};
  }

  Output* View::currentOutput() const {
    if (m_attachedTo != nullptr) {
      return m_attachedTo->currentOutput();
    }
    if (m_workspace != nullptr && m_workspace->group() != nullptr && m_workspace->group()->output() != nullptr) {
      return m_workspace->group()->output();
    }
    if (m_server != nullptr && m_server->scratchpadManager() != nullptr) {
      if (Output* output = m_server->scratchpadManager()->outputFor(this)) {
        return output;
      }
    }
    // Other floating views with no workspace use their scene coordinates.
    if (m_sceneTree != nullptr && m_server != nullptr && m_server->outputs().layout() != nullptr) {
      wlr_output* wlrOut = wlr_output_layout_output_at(
          m_server->outputs().layout(), layoutX() + (currentSize().width / 2), layoutY() + (currentSize().height / 2)
      );
      if (wlrOut != nullptr) {
        return m_server->outputs().fromWlr(wlrOut);
      }
    }
    return m_server->outputs().preferred();
  }

  void View::notifyOutputScale() {
    Output* output = currentOutput();
    if (output == nullptr || rootSurface() == nullptr) {
      return;
    }
    for (const auto& capture : m_captureSources) {
      umbrielfx_scene_capture_source_set_scale(capture->source, output->wlr()->scale * capture->factor);
    }
    forEachSurface(&Output::notifySurfaceScaleIter, output);
    forEachPopupSurface(&Output::notifySurfaceScaleIter, output);
    // Chrome that renders text follows the scale too.
    layoutChromeAttachment(m_chromeContentWidth, m_chromeContentHeight);
  }

  View::CaptureScaleClient& View::captureScaleClient(wl_client* client) {
    auto existing =
        std::ranges::find_if(m_captureScaleClients, [client](const auto& entry) { return entry->client == client; });
    if (existing != m_captureScaleClients.end()) {
      return **existing;
    }
    auto entry = std::make_unique<CaptureScaleClient>();
    entry->view = this;
    entry->client = client;
    entry->destroy.notify = onCaptureScaleClientDestroy;
    wl_client_add_destroy_listener(client, &entry->destroy);
    return *m_captureScaleClients.emplace_back(std::move(entry));
  }

  bool View::prepareCaptureScaleClient(wl_client* client, float initialFactor) {
    if (!m_mapped) {
      return false;
    }
    CaptureScaleClient& settings = captureScaleClient(client);
    if (settings.controller || settings.sourceRequested) {
      return false;
    }
    settings.factor = initialFactor > 0.0F ? initialFactor : 1.0F;
    settings.controller = true;
    return true;
  }

  void View::setCaptureScaleOverride(wl_client* client, float factor) {
    const float normalizedFactor = factor > 0.0F ? factor : 1.0F;
    captureScaleClient(client).factor = normalizedFactor;
    auto capture = std::ranges::find_if(m_captureSources, [client](const auto& entry) {
      return entry->client == client && !entry->revoked;
    });
    if (capture != m_captureSources.end()) {
      (*capture)->factor = normalizedFactor;
      if (Output* output = currentOutput()) {
        umbrielfx_scene_capture_source_set_scale((*capture)->source, output->wlr()->scale * (*capture)->factor);
      }
    }
  }

  void View::removeCaptureScaleController(wl_client* client) {
    auto settings = std::ranges::find_if(m_captureScaleClients, [client](const auto& entry) {
      return entry->client == client && entry->controller;
    });
    if (settings == m_captureScaleClients.end()) {
      return;
    }
    Output* output = currentOutput();
    for (const auto& capture : m_captureSources) {
      if (capture->client == client && !capture->revoked) {
        capture->factor = 1.0F;
        if (output != nullptr) {
          umbrielfx_scene_capture_source_set_scale(capture->source, output->wlr()->scale);
        }
      }
    }
    (*settings)->controller = false;
    (*settings)->factor = 1.0F;
  }

  void View::unconstrainPopup(wlr_xdg_popup* popup) {
    if (popup == nullptr || m_sceneTree == nullptr || m_toplevel == nullptr) {
      return;
    }
    Output* output = currentOutput();
    if (output == nullptr) {
      return;
    }

    wlr_box outputBox{};
    wlr_output_layout_get_box(m_server->outputs().layout(), output->wlr(), &outputBox);
    if (outputBox.width <= 0 || outputBox.height <= 0) {
      return;
    }

    wlr_box usable = output->usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      usable = outputBox;
    }

    int winX = 0;
    int winY = 0;
    const bool fullscreen = scheduledFullscreen() || currentFullscreen();
    if (fullscreen) {
      const wlr_box fullBox = fullscreenLayoutBox();
      winX = fullBox.x;
      winY = fullBox.y;
    } else {
      // Prefer the layout target over scene coordinates, which lag behind while the window animates or rearranges.
      const Cursor* cursor = m_server->cursor();
      const bool isDragging = cursor != nullptr && cursor->isDraggingView(this);
      const wlr_box winBox = !isDragging && m_workspace != nullptr ? targetBox() : wlr_box{};
      if (winBox.width > 0 && winBox.height > 0) {
        winX = winBox.x;
        winY = winBox.y;
      } else if (!wlr_scene_node_coords(&m_sceneTree->node, &winX, &winY)) {
        return;
      }
    }

    const PopupConstraintInput input{
        .fullscreen = fullscreen,
        .tiled = m_tiled,
        .geometry = geometryBox(),
        .scheduledWidth = scheduledSize().width,
        .outputBox = outputBox,
        .usableArea = usable,
        .winX = winX,
        .winY = winY,
    };
    const wlr_box box = calculatePopupConstraintBox(input);
    wlr_xdg_popup_unconstrain_from_box(popup, &box);
  }

  View* View::fromSurface(wlr_surface* surface) {
    // Both roles point their `data` at the view's content tree, which carries the view's tag.
    const auto viewFromContentTree = [](void* data) -> View* {
      auto* tree = static_cast<wlr_scene_tree*>(data);
      if (tree == nullptr) {
        return nullptr;
      }
      SceneNode* node = sceneNodeFrom(tree->node.data);
      if (node == nullptr || node->kind != SceneNodeKind::View) {
        return nullptr;
      }
      return static_cast<View*>(node);
    };
    wlr_surface* walk = surface;
    while (walk != nullptr) {
      if (wlr_xdg_toplevel* toplevel = wlr_xdg_toplevel_try_from_wlr_surface(walk)) {
        return viewFromContentTree(toplevel->base->data);
      }
      // Override-redirect X11 windows carry no content tree and resolve to no view.
      if (wlr_xwayland_surface* xsurface = wlr_xwayland_surface_try_from_wlr_surface(walk)) {
        return viewFromContentTree(xsurface->data);
      }
      if (wlr_xdg_popup* popup = wlr_xdg_popup_try_from_wlr_surface(walk)) {
        walk = popup->parent;
        continue;
      }
      break;
    }
    return nullptr;
  }

  wlr_scene_tree* View::homeTree() const {
    if (m_attachedTo != nullptr) {
      return m_attachedTo->m_attachmentTree;
    }
    const bool fs = scheduledFullscreen();
    if (m_workspace != nullptr) {
      return fs || m_workspace->liftedAboveFullscreen(this) ? m_workspace->fullscreenTree()
                                                            : m_workspace->viewLayer(m_tiled);
    }
    return fs ? m_server->sceneRoots().tree(SceneRoot::Fullscreen) : m_server->sceneRoots().tree(SceneRoot::Windows);
  }

  void View::deferActivation(bool trusted) {
    // A trusted launch request wins if clients race multiple tokens during role creation. An untrusted request must
    // not downgrade it before the first buffer arrives.
    if (trusted || !m_deferredActivationTrusted.has_value()) {
      m_deferredActivationTrusted = trusted;
    }
  }

  const wlr_xdg_toplevel_icon_v1_buffer* View::selectBestIconBuffer(const wlr_xdg_toplevel_icon_v1* icon) {
    if (icon == nullptr || wl_list_empty(&icon->buffers) != 0) {
      return nullptr;
    }
    const wlr_xdg_toplevel_icon_v1_buffer* bestEntry = nullptr;
    uint64_t bestPixels = 0;
    wlr_xdg_toplevel_icon_v1_buffer* entry = nullptr;
    wl_list_for_each(entry, &icon->buffers, link) {
      if (entry->buffer == nullptr || entry->buffer->width <= 0 || entry->buffer->height <= 0 || entry->scale <= 0) {
        continue;
      }
      const uint64_t pixels =
          static_cast<uint64_t>(entry->buffer->width) * static_cast<uint64_t>(entry->buffer->height);
      if (bestEntry == nullptr || pixels > bestPixels) {
        bestEntry = entry;
        bestPixels = pixels;
      }
    }
    return bestEntry;
  }

  void View::setXdgToplevelIcon(wlr_xdg_toplevel_icon_v1* icon) {
    if (m_pendingXdgIcon != nullptr) {
      wlr_xdg_toplevel_icon_v1_unref(m_pendingXdgIcon);
      m_pendingXdgIcon = nullptr;
    }
    if (icon != nullptr) {
      m_pendingXdgIcon = wlr_xdg_toplevel_icon_v1_ref(icon);
    }
    m_hasPendingXdgIcon = true;
  }

  void View::applyPendingXdgToplevelIcon() {
    if (!m_hasPendingXdgIcon) {
      return;
    }
    m_hasPendingXdgIcon = false;
    wlr_xdg_toplevel_icon_v1* pending = std::exchange(m_pendingXdgIcon, nullptr);

    if (m_xdgIcon != nullptr) {
      wlr_xdg_toplevel_icon_v1_unref(m_xdgIcon);
      m_xdgIcon = nullptr;
    }
    m_iconName.clear();

    if (pending != nullptr) {
      if (pending->name != nullptr) {
        m_iconName = pending->name;
      }
      if (wl_list_empty(&pending->buffers) == 0) {
        m_xdgIcon = pending;
        pending = nullptr;
      }
      if (pending != nullptr) {
        wlr_xdg_toplevel_icon_v1_unref(pending);
      }
    }

    notifyIconChanged();
  }

  void View::syncXwaylandIcon() {
    // Only the size is kept. The pixels stay with the X server until an observer requests them.
    const Xwayland::WmIconProperty property = m_server->xwayland()->readWmIcon(m_xsurface);
    const std::vector<WmIconImage> images = parseWmIcon(property.values);
    std::optional<WmIconSize> size;
    if (const WmIconImage* image = largestWmIconImage(images); image != nullptr) {
      size = WmIconSize{.width = image->width, .height = image->height};
    }
    // Every change of a set icon is announced, since an icon of the same size can still have new pixels.
    if (!size.has_value() && !m_xwaylandIconSize.has_value()) {
      return;
    }
    m_xwaylandIconSize = size;
    notifyIconChanged();
  }

  void View::notifyIconChanged() {
    static uint64_t nextSerial = 0;
    m_iconSerial = ++nextSerial;
    if (Overview* overview = m_server->overview()) {
      overview->refreshAppIcons(this);
    }
    if (ToplevelIconProtocol* protocol = m_server->toplevelIconProtocol(); protocol != nullptr) {
      protocol->notifyViewIconChanged(*this);
    }
  }

  std::optional<View::IconBufferInfo> View::iconBufferInfo() const {
    if (m_xwaylandIconSize.has_value()) {
      return IconBufferInfo{
          .width = m_xwaylandIconSize->width,
          .height = m_xwaylandIconSize->height,
          .scale = 1,
          .format = DRM_FORMAT_ARGB8888,
      };
    }
    const wlr_xdg_toplevel_icon_v1_buffer* bestEntry = selectBestIconBuffer(m_xdgIcon);
    if (bestEntry == nullptr) {
      return std::nullopt;
    }
    void* pixels = nullptr;
    uint32_t format = DRM_FORMAT_INVALID;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(
            bestEntry->buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &format, &stride
        )) {
      return std::nullopt;
    }
    const bool supported = (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888)
        && pixels != nullptr
        && stride >= static_cast<size_t>(bestEntry->buffer->width) * sizeof(uint32_t);
    wlr_buffer_end_data_ptr_access(bestEntry->buffer);
    if (!supported) {
      return std::nullopt;
    }
    return IconBufferInfo{
        .width = static_cast<uint32_t>(bestEntry->buffer->width),
        .height = static_cast<uint32_t>(bestEntry->buffer->height),
        .scale = static_cast<uint32_t>(bestEntry->scale),
        .format = format,
    };
  }

  std::optional<View::ExportedIconShm> View::exportIconShm() const {
    if (m_xwaylandIconSize.has_value()) {
      // Read again rather than kept: a request costs one bounded round trip, an icon change none beyond its size.
      const Xwayland::WmIconProperty property = m_server->xwayland()->readWmIcon(m_xsurface);
      const std::vector<WmIconImage> images = parseWmIcon(property.values);
      const WmIconImage* image = largestWmIconImage(images);
      if (image == nullptr) {
        return std::nullopt;
      }
      return exportIconPixels(image->width, image->height, DRM_FORMAT_ARGB8888, [image](std::span<uint32_t> out) {
        premultiplyWmIcon(image->argb, out);
      });
    }
    const wlr_xdg_toplevel_icon_v1_buffer* bestEntry = selectBestIconBuffer(m_xdgIcon);
    if (bestEntry == nullptr) {
      return std::nullopt;
    }
    wlr_buffer* buffer = bestEntry->buffer;
    void* pixels = nullptr;
    uint32_t format = DRM_FORMAT_INVALID;
    size_t srcStride = 0;
    if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &format, &srcStride)) {
      return std::nullopt;
    }
    std::optional<ExportedIconShm> result;
    const auto width = static_cast<uint32_t>(buffer->width);
    const auto height = static_cast<uint32_t>(buffer->height);
    const size_t rowBytes = static_cast<size_t>(width) * sizeof(uint32_t);
    if ((format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888)
        && pixels != nullptr
        && srcStride >= rowBytes) {
      const auto* src = static_cast<const uint8_t*>(pixels);
      result = exportIconPixels(width, height, format, [&](std::span<uint32_t> out) {
        for (uint32_t y = 0; y < height; ++y) {
          std::memcpy(
              out.subspan(static_cast<size_t>(y) * width).data(), src + static_cast<size_t>(y) * srcStride, rowBytes
          );
        }
      });
    }
    wlr_buffer_end_data_ptr_access(buffer);
    return result;
  }

  void View::setXdgTag(std::string_view tag) {
    if (m_xdgTag == tag) {
      return;
    }
    m_xdgTag = std::string(tag);
    m_server->scheduleIpcWindowsEvent();
    if (m_mapped) {
      applyDynamicRules();
    }
  }
} // namespace umbriel
