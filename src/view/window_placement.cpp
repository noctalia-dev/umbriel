#include "view/window_placement.h"

#include "core/log.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "view/foreign_toplevel.h"
#include "view/pointer_hold.h"
#include "view/popup_constraint.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cassert>
#include <optional>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  WindowPlacement::WindowPlacement(View& view, const ViewServices& services)
      : m_view(view), m_outputs(services.scene.outputs), m_roots(services.scene.roots),
        m_events(services.session.events), m_overview(services.desktop.overview), m_focus(services.focus),
        m_hold(services.hold) {}

  bool WindowPlacement::pinned() const { return m_view.attachment().root()->placement().ownPinned(); }

  void WindowPlacement::toggleFloating(bool focus) {
    if (!m_view.mapped() || !m_view.role().initialized()) {
      return;
    }
    const bool wasTiled = m_tiled;
    const bool keepMaximized = m_view.role().scheduledMaximized()
        && !m_view.role().scheduledFullscreen()
        && !m_view.role().currentFullscreen();
    const bool keepMaximizedToEdges = keepMaximized && m_view.maximize().toEdges();
    const std::optional<wlr_box> floatingRestore =
        keepMaximized && !wasTiled ? m_view.floatingGeometry().maximizeRestoreBox() : std::nullopt;
    if (floatingRestore
        && !m_savedScrollingExtent
        && m_view.ownWorkspace() != nullptr
        && m_view.ownWorkspace()->scrollingLayout() != nullptr
        && !m_view.ownWorkspace()->layoutConfig().scrolling.defaultExtentFraction) {
      // A window first opened floating has no earlier column extent. Seed its new column from the normal floating
      // size rather than the maximized client buffer; explicit layout defaults still choose their own extent. A
      // client-chosen width is one tile (same boundary as Workspace::layoutAttach) and never creates a wide column.
      const int primary = m_view.ownWorkspace()->scrollingVertical() ? floatingRestore->height : floatingRestore->width;
      m_savedScrollingExtent.px = std::min(primary, m_view.ownWorkspace()->scrollViewportExtent());
    }
    if (keepMaximized && wasTiled) {
      // Recover the ordinary column geometry before detaching. A first-time float restores that size; a window
      // that has floated before keeps its remembered floating size and position.
      if (keepMaximizedToEdges) {
        m_view.maximize().setToEdges(false, false);
      }
      m_view.maximize().set(false, false);
      if (!m_view.floatingGeometry().memory().size() && m_view.ownWorkspace() != nullptr) {
        m_view.ownWorkspace()->flushArrange();
        const wlr_box normal = m_view.ownWorkspace()->layout().targetBox(&m_view);
        if (normal.width > 0 && normal.height > 0) {
          const SizeHints hints = m_view.role().sizeHints();
          m_view.floatingGeometry().rememberSize(clampWidth(normal.width, hints), clampHeight(normal.height, hints));
        }
      }
    }
    setFloating(wasTiled, focus);
    if (wasTiled == m_tiled) {
      return;
    }
    if (keepMaximized) {
      if (m_tiled) {
        // Retiling restores the ordinary column extent. Maximize that column again so only the maximize binding
        // consumes its restore extent. Keep the maximized float's geometry out of its normal floating memory.
        if (floatingRestore) {
          m_view.floatingGeometry().rememberSize(floatingRestore->width, floatingRestore->height);
          m_view.floatingGeometry().rememberPosition({.x = floatingRestore->x, .y = floatingRestore->y});
        }
        m_view.floatingGeometry().setMaximizeRestoreBox(std::nullopt);
      } else {
        // The client can still be committing its maximized tile. Record the floating target explicitly so maximize
        // captures the restore size before the client acknowledges the ordinary-size configure.
        const auto restore = m_view.role().scheduledSize();
        m_view.floatingSize().request(restore.width, restore.height);
      }
      if (keepMaximizedToEdges) {
        m_view.maximize().setToEdges(true);
      } else {
        m_view.maximize().set(true);
      }
    }
  }

  void WindowPlacement::restorePinnedSceneParent() {
    if (!m_pinned) {
      return;
    }
    DesktopOutput* output = m_view.currentOutput();
    m_roots.liftPinnedAboveFullscreen();
    m_view.stacking().setParent(output != nullptr ? output->pinnedRoot() : m_roots.tree(SceneRoot::Pinned));
    m_view.setNodeEnabled(true);
    m_view.stacking().raise();
  }

  void WindowPlacement::applyPinnedState() {
    m_pinned = true;
    m_events.changed(StateEvent::Windows);
    restorePinnedSceneParent();
    if (m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->syncViewPresentation(&m_view);
      if (m_view.ownWorkspace()->group() != nullptr && m_view.ownWorkspace()->group()->output() != nullptr) {
        wlr_output_schedule_frame(m_view.ownWorkspace()->group()->output()->wlr());
      }
    }
    if (Overview& overview = m_overview; overview.active()) {
      overview.onViewPinnedChanged(&m_view);
    }
  }

  void WindowPlacement::dropPinned() {
    m_pinned = false;
    m_restoreTiledAfterUnpin = false;
  }

  void WindowPlacement::togglePinned() { setPinned(!m_pinned, true); }

  void WindowPlacement::setPinned(bool pinned, bool focus) {
    assert(!m_view.attachment().attached());
    if (!m_view.mapped()
        || !m_view.role().initialized()
        || (pinned && (m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen()))
        || pinned == m_pinned) {
      return;
    }
    m_view.drag().resetResizePhysics();
    if (pinned) {
      m_restoreTiledAfterUnpin = m_tiled;
      if (m_tiled) {
        setFloating(true, false);
      }
      applyPinnedState();
      // Pinning a window on a hidden workspace hands it to the output's active workspace.
      if (m_view.ownWorkspace() != nullptr
          && !m_view.ownWorkspace()->active()
          && m_view.ownWorkspace()->group() != nullptr) {
        if (Workspace* active = m_view.ownWorkspace()->group()->active(); active != nullptr && active->active()) {
          m_view.setWorkspace(active);
        }
      }
      if (focus) {
        m_focus.focusView(&m_view);
      }
      m_view.ruleEffects().refreshState();
      // A float pins without touching the layout, so the occupancy questions need a pass of their own.
      m_view.placementFactsChanged();
      return;
    }

    const bool restoreTiled = m_restoreTiledAfterUnpin;
    m_restoreTiledAfterUnpin = false;
    m_pinned = false;
    m_events.changed(StateEvent::Windows);
    if (restoreTiled) {
      setFloating(false, focus);
      if (Overview& overview = m_overview; overview.active()) {
        overview.onViewPinnedChanged(&m_view);
      }
      return;
    }
    if (m_view.ownWorkspace() != nullptr) {
      m_view.stacking().setParent(m_view.ownWorkspace()->viewLayer(false));
      m_view.setOnActiveWorkspace(m_view.ownWorkspace()->active());
      m_view.ownWorkspace()->syncFloatingStack(&m_view);
      m_view.ownWorkspace()->syncViewPresentation(&m_view);
    }
    m_view.setNodeEnabled(m_view.ownWorkspaceShown());
    if (Overview& overview = m_overview; overview.active()) {
      overview.onViewPinnedChanged(&m_view);
    }
    m_view.ruleEffects().refreshState();
    m_view.placementFactsChanged();
  }

  void WindowPlacement::floatForStacking() {
    if (m_tiled) {
      const bool fullscreen = m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen();
      const auto restore = m_view.floatingGeometry().fullscreenRestoreBox();
      toggleFloating(false);
      if (fullscreen) {
        m_view.fullscreen().set(true);
        // The internal tiled fullscreen exit discards this box. The layout transition must preserve the floating
        // episode that started before fullscreen, rather than capture the fullscreen client buffer on re-entry.
        if (restore) {
          m_view.floatingGeometry().setFullscreenRestoreBox(restore);
        }
      }
    }
    m_floatedByStacking = true;
  }

  void WindowPlacement::adoptStackingFloat() {
    m_tiled = false;
    m_view.presentation().forgetTiledRequest();
    m_floatedByStacking = true;
    const bool fullscreen = m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen();
    m_view.stacking().setParent(
        fullscreen ? m_view.ownWorkspace()->fullscreenTree() : m_view.ownWorkspace()->viewLayer(false)
    );
    m_view.ownWorkspace()->syncFloatingStack(&m_view);
  }

  void WindowPlacement::setFloating(bool floating, bool focus, TilePlacement placement) {
    if (!floating
        && placement == TilePlacement::Layout
        && m_view.ownWorkspace() != nullptr
        && m_view.ownWorkspace()->layoutMode() == LayoutMode::Stacking) {
      m_floatedByStacking = true;
      return;
    }
    assert(!m_view.attachment().attached());
    if (!m_view.mapped() || !m_view.role().initialized()) {
      return;
    }
    kLog.debug(
        "set_floating '{}' [{}] -> {} (tiled={}, pinned={}, fs={})",
        m_view.role().appId() != nullptr ? m_view.role().appId() : "?", static_cast<const void*>(&m_view), floating,
        m_tiled, m_pinned, m_view.role().scheduledFullscreen()
    );
    // A no-op request must stay a no-op: a redundant "make tiled" call must not unfullscreen or cancel the size
    // animation.
    const bool wantTiled = !floating;
    if (m_tiled == wantTiled) {
      return;
    }
    // A window shows before it joins the layout, which cannot hold a hidden tile.
    if (!floating && m_view.minimize().minimized()) {
      m_view.minimize().set(false);
    }
    m_floatedByStacking = false;
    if (!floating) {
      m_view.region().forget();
    }
    if (m_view.maximize().toEdges()) {
      m_view.maximize().setToEdges(false, false);
    }
    m_view.maximize().dropFloating();
    const bool unpinning = !floating && m_pinned;
    if (unpinning) {
      m_pinned = false;
      m_restoreTiledAfterUnpin = false;
      m_view.fullscreen().forgetPinned();
      if (m_view.ownWorkspace() != nullptr) {
        m_view.stacking().setParent(m_view.ownWorkspace()->viewLayer(false));
        m_view.setOnActiveWorkspace(m_view.ownWorkspace()->active());
      }
    }
    m_view.presentation().cancelSizeAnimation();
    const bool fullscreen = m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen();
    // Only the float direction leaves fullscreen (it owns its own scene tree). Re-tiling a fullscreen view keeps the
    // state and re-inserts it as a fullscreen column, so the client never sees a transient column-sized configure.
    if (floating && fullscreen) {
      m_view.fullscreen().set(false, FullscreenExitLayout::DeferToCaller);
      // Remember to restore on the next re-tile. Set after setFullscreen,
      // which clears the flag on every leave-fullscreen path.
      m_view.fullscreen().restoreOnTile();
    }
    // Consume the memory: a client that itself left fullscreen while floating cleared it (through
    // its request), so this only fires for a float episode the client still considers fullscreen.
    const bool refullscreen = !floating && m_view.fullscreen().takeTileRestore() && !fullscreen;
    const bool remaximize = !floating && m_view.maximize().takeTileRestore();

    if (floating) {
      auto [keepWidth, keepHeight] = m_view.floatingSize().restoreSize();
      // Where the layout puts the tile, read before it leaves the layout. The drawn node lags behind a pending arrange
      // (after a move to another output it is still on the old one), so placing from it would depend on frame timing.
      wlr_box slot{.x = m_view.motion().targetX(), .y = m_view.motion().targetY(), .width = 0, .height = 0};
      if (m_view.ownWorkspace() != nullptr) {
        const Workspace::ReleasedTile released = m_view.ownWorkspace()->releaseTile(m_view);
        if (released.slot) {
          slot = *released.slot;
        }
        if (released.extent) {
          m_savedScrollingExtent = {.px = std::nullopt, .fraction = released.extent};
          m_view.maximize().restoreOnTile(released.remaximize);
        }
      }
      const int keepX = slot.x;
      const int keepY = slot.y;
      m_tiled = false;
      m_view.presentation().leaveTile();
      if (m_view.ownWorkspace() != nullptr) {
        m_view.stacking().setParent(m_view.ownWorkspace()->viewLayer(m_tiled));
        m_view.ownWorkspace()->syncFloatingStack(&m_view);
      }
      const wlr_box usable = m_view.floatingGeometry().usableArea();
      const SizeHints hints = m_view.role().sizeHints();
      // The restored size leaves room in the usable area for the title bar and borders. A tab gets its title bar only
      // once it floats, so its tile height can leave no room for it.
      const int border = m_view.chrome().decoration().totalBorderWidth();
      if (usable.width > 0) {
        keepWidth = std::min(keepWidth, clampWidth(usable.width - 2 * border, hints));
      }
      if (usable.height > 0) {
        keepHeight =
            std::min(keepHeight, clampHeight(usable.height - 2 * border - m_view.chrome().titleBarHeight(), hints));
      }
      const auto [defaultWidth, defaultHeight] = m_view.floatingGeometry().takeDefaultSize(keepWidth, keepHeight);
      keepWidth = defaultWidth;
      keepHeight = defaultHeight;
      // Do not clear xdg tiled edges: GTK/Qt often resize (CSD / preferred size) when
      // tiled state is dropped. Floating is a compositor layout concern.
      if (keepWidth > 0
          && keepHeight > 0
          && (m_view.role().scheduledSize().width != keepWidth || m_view.role().scheduledSize().height != keepHeight)) {
        m_view.floatingSize().request(keepWidth, keepHeight);
      }
      m_view.presentation().beginResizeAnimation(keepWidth, keepHeight);
      int floatX = keepX + 50;
      int floatY = keepY + 50;
      if (const auto positioned = m_view.floatingGeometry().takeDefaultPosition(keepWidth, keepHeight)) {
        floatX = positioned->x;
        floatY = positioned->y;
      } else if (const auto restored = m_view.floatingGeometry().memory().restoredOrigin(usable)) {
        floatX = restored->x;
        floatY = restored->y;
      }
      if (usable.width > 0 && usable.height > 0 && keepWidth > 0 && keepHeight > 0) {
        const int decoration = m_view.chrome().decoration().totalBorderWidth();
        const int minX = usable.x + decoration;
        const int minY = usable.y + decoration;
        const int maxX = usable.x + usable.width - decoration - keepWidth;
        const int maxY = usable.y + usable.height - decoration - keepHeight;
        floatX = std::clamp(floatX, minX, std::max(minX, maxX));
        floatY = std::clamp(floatY, minY, std::max(minY, maxY));
        m_view.floatingGeometry().rememberPosition({.x = floatX, .y = floatY});
      }
      m_view.motion().animateTo(floatX, floatY);
      m_view.floatingSize().syncSurfaceClip();
      // Keep the focus ring when floating a tiled window.
      m_view.chrome().showBorders(true);
      if (focus) {
        m_focus.focusView(&m_view);
      }
      m_view.foreign().syncState();
      if (Overview& overview = m_overview; overview.active()) {
        overview.onViewFloatingChanged(&m_view);
      }
      m_view.ruleEffects().refreshState();
      return;
    }

    const wlr_box geo = m_view.role().geometry();
    // A fullscreen geometry is not a floating size; remembering it would make
    // the next float episode restore output-sized dimensions.
    if (!fullscreen && geo.width > 0 && geo.height > 0) {
      m_view.floatingGeometry().rememberSize(geo.width, geo.height);
    }
    m_view.floatingGeometry().rememberPosition({.x = m_view.motion().targetX(), .y = m_view.motion().targetY()});

    m_view.floatingSize().clearRequest();
    m_tiled = true;
    m_view.fullscreen().forgetPinned();
    // Restore the fullscreen the float toggle dropped BEFORE the layout attach: arrange then sizes the column to the
    // full output instead of a regular column width, and the client sees no transient windowed configure. setFullscreen
    // also reparents and disables borders.
    if (refullscreen) {
      m_view.fullscreen().set(true);
    }
    const bool wantFullscreen = fullscreen || refullscreen;
    if (m_view.ownWorkspace() != nullptr) {
      m_view.stacking().setParent(m_view.stacking().homeTree());
      m_view.ownWorkspace()->syncFloatingStack(&m_view);
    }
    m_view.role().setTiled(WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT);
    m_view.maximize().setState(false);
    m_view.chrome().decoration().ensureBorders(m_view.contentTree());
    m_view.chrome().decoration().setBordersEnabled(!wantFullscreen);
    m_view.chrome().updateBorderGeometry();
    if (m_view.ownWorkspace() != nullptr && placement == TilePlacement::Layout) {
      m_view.ownWorkspace()->layoutAttach(&m_view);
    }
    m_view.chrome().applyCornerRadius();
    m_view.chrome().updateShadow();
    if (focus) {
      m_focus.focusView(&m_view);
    }
    // FullscreenState::set() is not re-run on this path, so its scroll snap does not happen; without it the strip can
    // rest showing the neighbor column beside a viewport-wide fullscreen column.
    if (wantFullscreen && m_view.ownWorkspace() != nullptr && placement == TilePlacement::Layout) {
      m_view.ownWorkspace()->presentTileChange(m_view, Workspace::ArrangeTiming::NextFrame, false);
    }
    // Restore a saved extent only when this view owns the column it created. Joining a named column preserves that
    // column's established extent.
    if (!wantFullscreen
        && m_view.ownWorkspace() != nullptr
        && m_view.ownWorkspace()->restoreTileExtent(
            m_view, m_savedScrollingExtent.px, m_savedScrollingExtent.fraction,
            !m_view.openingRules().columnName() || m_view.openingRules().ownsColumnExtent()
        )) {
      m_savedScrollingExtent = {};
    }
    if (remaximize && !wantFullscreen && placement == TilePlacement::Layout) {
      m_view.maximize().set(true);
    }
    m_view.foreign().syncState();
    if (Overview& overview = m_overview; overview.active()) {
      if (unpinning) {
        overview.onViewPinnedChanged(&m_view);
      } else {
        overview.onViewFloatingChanged(&m_view);
      }
    }
    m_view.ruleEffects().refreshState();
  }

  wlr_box WindowPlacement::targetBox() const {
    // A window that mapped in this same dispatch has its arrange still pending, so its slot is missing or stale.
    const bool inLayout = m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->layout().columnOf(&m_view) >= 0;
    if (inLayout) {
      m_view.ownWorkspace()->flushArrange();
      if (const wlr_box box = m_view.ownWorkspace()->scrolledTargetBox(&m_view); box.width > 0 && box.height > 0) {
        return box;
      }
    }
    if (m_view.role().scheduledFullscreen()) {
      // Fullscreen takes the output's size; the strip still places a tiled one at its column.
      const wlr_box area = m_view.fullscreen().area();
      return {m_view.motion().targetX(), m_view.motion().targetY(), area.width, area.height};
    }
    // A float's scheduled size is the one a maximize or resize is taking it to, and the client's own once it settled.
    const wlr_box geometry = m_view.role().geometry();
    const int width = m_view.role().scheduledSize().width > 0 ? m_view.role().scheduledSize().width : geometry.width;
    const int height =
        m_view.role().scheduledSize().height > 0 ? m_view.role().scheduledSize().height : geometry.height;
    return {m_view.motion().targetX(), m_view.motion().targetY(), width, height};
  }

  void WindowPlacement::unconstrainPopup(wlr_xdg_popup* popup) const {
    DesktopOutput* output = m_view.currentOutput();
    if (output == nullptr) {
      return;
    }

    wlr_box outputBox{};
    wlr_output_layout_get_box(m_outputs.layout(), output->wlr(), &outputBox);
    if (outputBox.width <= 0 || outputBox.height <= 0) {
      return;
    }

    wlr_box usable = output->usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      usable = outputBox;
    }

    int winX = 0;
    int winY = 0;
    const bool fullscreen = m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen();
    if (fullscreen) {
      const wlr_box fullBox = m_view.fullscreen().layoutBox();
      winX = fullBox.x;
      winY = fullBox.y;
    } else {
      // Prefer the layout target over scene coordinates, which lag behind while the window animates or rearranges.
      const bool isDragging = m_hold.moves(&m_view);
      const wlr_box winBox = !isDragging && m_view.ownWorkspace() != nullptr ? targetBox() : wlr_box{};
      if (winBox.width > 0 && winBox.height > 0) {
        winX = winBox.x;
        winY = winBox.y;
      } else if (!wlr_scene_node_coords(&m_view.sceneTree()->node, &winX, &winY)) {
        return;
      }
    }

    const PopupConstraintInput input{
        .fullscreen = fullscreen,
        .tiled = m_tiled,
        .geometry = m_view.role().geometry(),
        .scheduledWidth = m_view.role().scheduledSize().width,
        .outputBox = outputBox,
        .usableArea = usable,
        .winX = winX,
        .winY = winY,
    };
    const wlr_box box = calculatePopupConstraintBox(input);
    wlr_xdg_popup_unconstrain_from_box(popup, &box);
  }

} // namespace umbriel
