#pragma once

#include "view/floating.h"
#include "view/pointer_hold.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class Cursor;
  class Layout;
  class View;
  class Workspace;
  struct ResizeGrab;

  // Resizing a window by its edges with a held button: a floating window directly, or around its center, and a tile
  // through its layout. A press can wait to become one.
  class WindowResize {
  public:
    explicit WindowResize(Cursor& cursor);
    ~WindowResize();

    WindowResize(const WindowResize&) = delete;
    WindowResize& operator=(const WindowResize&) = delete;

    // Holds a press on `edges`, where the pointer is now.
    void await(View& view, uint32_t edges, bool edgeDrag);
    struct Awaited {
      View* view = nullptr;
      uint32_t edges = 0;
      double startX = 0;
      double startY = 0;
      bool edgeDrag = false;
    };
    // The press held by await(), until it becomes a resize or ends.
    std::optional<Awaited> awaited() const;

    // False when nothing at the pointer can be resized. A tile's edges are resolved from the pointer unless given.
    bool begin(View& view, uint32_t edges, bool edgeDrag, FloatingResizeMode mode);
    // The resize was announced: lets the window follow it.
    void present();
    // Follows the pointer. False when the resize lost its layout.
    [[nodiscard]] bool motion();
    // The button came up: keeps what the resize made of the layout.
    void commit();
    // Ends in two steps, around telling windows that the button let go of them.
    void end();
    void restorePresentation();

    View* view() const;
    uint32_t edges() const;
    bool aroundCenter() const;
    PointerHold::State hold() const;
    // Its edges mean something in a layout, not just on the window.
    bool dependsOnLayout() const;
    // The layout it was started in is no longer its workspace's.
    bool stale() const;

  private:
    // A Mod+right-click, or a press on a maximized tile's edge, awaiting enough
    // pointer motion to become a resize. The real grab would drop the maximize
    // bookkeeping (scrolling clears the saved width fraction at grab start);
    // as a grab state the press still sits behind the release, swallow,
    // isPassthrough() and reset paths. The edges are the press point's, since
    // the thirds zones make them position-sensitive.
    struct Press {
      Awaited press;
      // Where the edges were resolved; a layout or axis change invalidates them
      // (a floating press keeps nullptr: its edges are plain flags).
      Workspace* workspace = nullptr;
      const Layout* layout = nullptr;
    };
    struct Floating {
      View* view = nullptr;
      double offsetX = 0;
      double offsetY = 0;
      wlr_box geometry{};
      uint32_t edges = 0;
      FloatingResizeMode mode = FloatingResizeMode::Edges;
    };
    struct Tiled {
      View* view = nullptr;
      Workspace* workspace = nullptr;
      double startX = 0;
      double startY = 0;
      uint32_t edges = 0;
      std::unique_ptr<ResizeGrab> session;
      // Started on a tile's edge without the modifier: grows the tile no further than one viewport, keeps its last
      // frame against the fixed edge, and slides it back over the space it opened at its start on release.
      bool edgeDrag = false;
    };

    bool beginTiled(View& view, uint32_t edges, bool edgeDrag);
    void beginFloating(View& view, uint32_t edges);
    void beginCenter(View& view);
    void resizeFloating(const Floating& grab) const;
    [[nodiscard]] bool resizeTiled(const Tiled& grab) const;

    Cursor& m_cursor;
    std::variant<std::monostate, Press, Floating, Tiled> m_state;
    // What an ended resize still has to put back.
    View* m_endedView = nullptr;
    Workspace* m_endedWorkspace = nullptr;
  };

} // namespace umbriel
