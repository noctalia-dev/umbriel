#include "input/window_resize.h"

#include "input/cursor.h"
#include "input/tiled_edges.h"
#include "layout/layout.h"
#include "scene/presentation_coords.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <utility>

namespace umbriel {

  namespace {
    // One axis of a floating resize: moves the dragged end of [low, high) to `border` within the client's limits.
    struct Span {
      int low = 0;
      int high = 0;

      void dragLow(double border, int minimum, int maximum) {
        low = static_cast<int>(border);
        if (high - low < minimum) {
          low = high - minimum;
        }
        if (maximum > 0 && high - low > maximum) {
          low = high - maximum;
        }
      }
      void dragHigh(double border, int minimum, int maximum) {
        high = static_cast<int>(border);
        if (high - low < minimum) {
          high = low + minimum;
        }
        if (maximum > 0 && high - low > maximum) {
          high = low + maximum;
        }
      }
    };
  } // namespace

  WindowResize::WindowResize(Cursor& cursor) : m_cursor(cursor) {}
  WindowResize::~WindowResize() = default;

  void WindowResize::await(View& view, uint32_t edges, bool edgeDrag) {
    Workspace* workspace = view.placement().tiled() ? view.workspace() : nullptr;
    m_state = Press{
        .press =
            {.view = &view,
             .edges = edges,
             .startX = m_cursor.wlr()->x,
             .startY = m_cursor.wlr()->y,
             .edgeDrag = edgeDrag},
        .workspace = workspace,
        .layout = workspace != nullptr ? &workspace->layout() : nullptr,
    };
  }

  std::optional<WindowResize::Awaited> WindowResize::awaited() const {
    const auto* press = std::get_if<Press>(&m_state);
    return press != nullptr ? std::optional{press->press} : std::nullopt;
  }

  bool WindowResize::begin(View& view, uint32_t edges, bool edgeDrag, FloatingResizeMode mode) {
    if (view.placement().tiled()) {
      return beginTiled(view, edges, edgeDrag);
    }
    if (mode == FloatingResizeMode::Center) {
      beginCenter(view);
      return true;
    }
    if (edges == 0) {
      return false;
    }
    beginFloating(view, edges);
    return true;
  }

  bool WindowResize::beginTiled(View& view, uint32_t edges, bool edgeDrag) {
    Workspace* workspace = view.workspace();
    if (workspace == nullptr || workspace->group() == nullptr || workspace->group()->output() == nullptr) {
      return false;
    }
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    Layout& layout = workspace->layout();
    uint32_t resolved = 0;
    if (edgeDrag) {
      resolved = edges;
    } else if (edges != 0 && !maximizedTile(&view)) {
      resolved = layout.resolveResizeEdges(&view, edges, x, y);
    } else {
      resolved = tiledResizeEdges(&view, x, y);
    }
    if (resolved == 0) {
      revealClickedTile(&view);
      return false;
    }
    m_cursor.constraints().clear();
    if (view.maximize().toEdges()) {
      view.maximize().setToEdges(false, false);
    }
    std::unique_ptr<ResizeGrab> session = layout.beginResize(&view, resolved, workspace->tiledArea());
    if (session == nullptr) {
      return false;
    }
    if (session->unmaximizeOnBegin()) {
      view.maximize().setState(false);
    }
    if (edgeDrag) {
      // An edge drag grows a tile no further than maximizing it would.
      session->limitToViewport();
    }
    m_state = Tiled{
        .view = &view,
        .workspace = workspace,
        .startX = m_cursor.wlr()->x,
        .startY = m_cursor.wlr()->y,
        .edges = resolved,
        .session = std::move(session),
        .edgeDrag = edgeDrag,
    };
    return true;
  }

  void WindowResize::beginFloating(View& view, uint32_t edges) {
    m_cursor.constraints().clear();
    if (view.maximize().toEdges()) {
      view.maximize().setToEdges(false, false);
    }
    const wlr_fbox presented = view.motion().presentedBox();
    const double borderX = presented.x + ((edges & WLR_EDGE_RIGHT) != 0 ? presented.width : 0.0);
    const double borderY = presented.y + ((edges & WLR_EDGE_BOTTOM) != 0 ? presented.height : 0.0);
    m_state = Floating{
        .view = &view,
        .offsetX = m_cursor.wlr()->x - borderX,
        .offsetY = m_cursor.wlr()->y - borderY,
        .geometry = roundedBox(presented),
        .edges = edges,
    };
  }

  void WindowResize::beginCenter(View& view) {
    m_cursor.constraints().clear();
    const wlr_box content = view.presentation().contentBox();
    // The size grows from the one FloatingSize::beginResize() anchors.
    m_state = Floating{
        .view = &view,
        .offsetX = m_cursor.wlr()->x,
        .offsetY = m_cursor.wlr()->y,
        .geometry = {.x = 0, .y = 0, .width = content.width, .height = content.height},
        .mode = FloatingResizeMode::Center,
    };
  }

  void WindowResize::present() {
    if (const auto* grab = std::get_if<Floating>(&m_state)) {
      View* view = grab->view;
      const uint32_t edges = grab->edges;
      view->floatingSize().beginResize(edges, grab->mode);
      view->drag().beginResizePhysics(edges);
    }
  }

  bool WindowResize::motion() {
    if (const auto* grab = std::get_if<Floating>(&m_state)) {
      resizeFloating(*grab);
    } else if (const auto* grab = std::get_if<Tiled>(&m_state)) {
      return resizeTiled(*grab);
    }
    // Motion inside the slop of a pending press belongs to that press.
    return true;
  }

  void WindowResize::resizeFloating(const Floating& grab) const {
    const double borderX = m_cursor.wlr()->x - grab.offsetX;
    const double borderY = m_cursor.wlr()->y - grab.offsetY;
    const SizeHints hints = grab.view->role().sizeHints();
    if (grab.mode == FloatingResizeMode::Center) {
      grab.view->floatingSize().resize(
          clampWidth(centeredResizeExtent(grab.geometry.width, borderX), hints),
          clampHeight(centeredResizeExtent(grab.geometry.height, borderY), hints)
      );
      return;
    }
    Span horizontal{.low = grab.geometry.x, .high = grab.geometry.x + grab.geometry.width};
    Span vertical{.low = grab.geometry.y, .high = grab.geometry.y + grab.geometry.height};
    if ((grab.edges & WLR_EDGE_TOP) != 0) {
      vertical.dragLow(borderY, hints.minHeight, hints.maxHeight);
    } else if ((grab.edges & WLR_EDGE_BOTTOM) != 0) {
      vertical.dragHigh(borderY, hints.minHeight, hints.maxHeight);
    }
    if ((grab.edges & WLR_EDGE_LEFT) != 0) {
      horizontal.dragLow(borderX, hints.minWidth, hints.maxWidth);
    } else if ((grab.edges & WLR_EDGE_RIGHT) != 0) {
      horizontal.dragHigh(borderX, hints.minWidth, hints.maxWidth);
    }
    grab.view->floatingSize().resize(horizontal.high - horizontal.low, vertical.high - vertical.low);
  }

  bool WindowResize::resizeTiled(const Tiled& grab) const {
    if (grab.workspace->group() == nullptr || grab.workspace->group()->output() == nullptr || stale()) {
      return false;
    }
    grab.session->applyDelta(
        m_cursor.wlr()->x - grab.startX, m_cursor.wlr()->y - grab.startY, grab.workspace->tiledArea()
    );
    grab.view->maximize().setState(false);
    grab.workspace->markArrange(false);
    return true;
  }

  void WindowResize::commit() {
    if (const auto* press = std::get_if<Press>(&m_state)) {
      // A deferred resize that never left the click's slop ends as a plain
      // click. Its press reached no client, so its release is swallowed too rather
      // than delivered unmatched; a Mod+right-click pair stays recorded
      // for the double-click.
      revealClickedTile(press->press.view);
      return;
    }
    const auto* grab = std::get_if<Tiled>(&m_state);
    if (grab == nullptr) {
      return;
    }
    // A click that moved nothing leaves the layout as it was.
    if (grab->edgeDrag && (m_cursor.wlr()->x != grab->startX || m_cursor.wlr()->y != grab->startY)) {
      grab->session->closeStartGap();
    }
    if (grab->workspace->focusedView() == grab->view) {
      grab->workspace->reevaluateFocusedColumn();
    }
    grab->workspace->markArrange(true);
  }

  void WindowResize::end() {
    const auto* tiled = std::get_if<Tiled>(&m_state);
    m_endedWorkspace = tiled != nullptr ? tiled->workspace : nullptr;
    const auto* floating = std::get_if<Floating>(&m_state);
    m_endedView = floating != nullptr ? floating->view : nullptr;
    if (m_endedView != nullptr) {
      m_endedView->floatingSize().finishResize();
      m_endedView->drag().endResizePhysics();
    }
    m_state = std::monostate{};
  }

  void WindowResize::restorePresentation() {
    Workspace* workspace = std::exchange(m_endedWorkspace, nullptr);
    View* view = std::exchange(m_endedView, nullptr);
    // Resize scaling belongs to the grab, including every sibling tile it resizes. Clear it before restoring clips:
    // an unchanged clip otherwise keeps the scaled source/destination until the client commits again.
    if (workspace != nullptr) {
      for (View* resized : workspace->allViews()) {
        if (resized->mapped() && resized->placement().tiled()) {
          resized->presentation().resetCrop();
          resized->presentation().sync();
        }
      }
    } else if (view != nullptr && view->mapped()) {
      view->presentation().resetCrop();
      view->floatingSize().adoptClientSize();
      view->presentation().sync();
    }
  }

  View* WindowResize::view() const { return hold().view; }

  uint32_t WindowResize::edges() const {
    if (const auto* press = std::get_if<Press>(&m_state)) {
      return press->press.edges;
    }
    if (const auto* grab = std::get_if<Floating>(&m_state)) {
      return grab->edges;
    }
    const auto* grab = std::get_if<Tiled>(&m_state);
    return grab != nullptr ? grab->edges : 0;
  }

  bool WindowResize::aroundCenter() const {
    const auto* grab = std::get_if<Floating>(&m_state);
    return grab != nullptr && grab->mode == FloatingResizeMode::Center;
  }

  PointerHold::State WindowResize::hold() const {
    using Kind = PointerHold::Kind;
    if (const auto* press = std::get_if<Press>(&m_state)) {
      return {.kind = Kind::Press, .view = press->press.view};
    }
    if (const auto* grab = std::get_if<Floating>(&m_state)) {
      return {.kind = Kind::FloatingResize, .view = grab->view};
    }
    if (const auto* grab = std::get_if<Tiled>(&m_state)) {
      return {
          .kind = grab->edgeDrag ? Kind::TiledEdgeResize : Kind::TiledResize,
          .view = grab->view,
          .workspace = grab->workspace,
      };
    }
    return {};
  }

  bool WindowResize::dependsOnLayout() const { return !std::holds_alternative<Floating>(m_state); }

  bool WindowResize::stale() const {
    if (const auto* press = std::get_if<Press>(&m_state)) {
      // The deferred press carries press-time edges; a layout swap since then
      // makes them mean something else.
      return press->layout != nullptr
          && (press->press.view->workspace() != press->workspace || &press->workspace->layout() != press->layout);
    }
    const auto* grab = std::get_if<Tiled>(&m_state);
    return grab != nullptr && grab->session->ownerLayout() != &grab->workspace->layout();
  }

} // namespace umbriel
