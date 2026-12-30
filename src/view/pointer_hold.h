#pragma once

#include <cstdint>

namespace umbriel {

  class View;
  class Workspace;

  // What a held button is doing to a window or its strip, for the windows and workspaces that draw around it. Input
  // keeps it in step with the grab it runs.
  class PointerHold {
  public:
    enum class Kind : uint8_t {
      None,
      Press, // may still become a move or a resize
      Pan,
      Move,
      ToplevelDrag, // a client's data drag carries the window
      FloatingResize,
      TiledResize,
      TiledEdgeResize, // started by dragging an edge without the modifier
    };
    struct State {
      Kind kind = Kind::None;
      View* view = nullptr;
      const Workspace* workspace = nullptr;
      // The move has not lifted the window yet.
      bool pending = false;
    };

    PointerHold() = default;
    PointerHold(const PointerHold&) = delete;
    PointerHold& operator=(const PointerHold&) = delete;

    void set(State state) { m_state = state; }

    bool none() const { return m_state.kind == Kind::None; }
    // True while `view` is under an interactive move and spans outputs unclipped. Layout code must not re-clip it
    // during the drag.
    bool moves(const View* view) const {
      return view != nullptr
          && m_state.view == view
          && !m_state.pending
          && (m_state.kind == Kind::Move || m_state.kind == Kind::ToplevelDrag);
    }
    bool resizes(const View* view) const {
      return view != nullptr && m_state.view == view && (m_state.kind == Kind::FloatingResize || resizesTile());
    }
    // A tiled resize updates every view in its workspace without size animations trailing the pointer.
    bool resizes(const Workspace* workspace) const {
      return workspace != nullptr && m_state.workspace == workspace && resizesTile();
    }
    bool resizesEdge(const Workspace* workspace) const {
      return resizes(workspace) && m_state.kind == Kind::TiledEdgeResize;
    }
    // The window a client's data drag is carrying, or null.
    View* toplevelDrag() const { return m_state.kind == Kind::ToplevelDrag ? m_state.view : nullptr; }

  private:
    bool resizesTile() const { return m_state.kind == Kind::TiledResize || m_state.kind == Kind::TiledEdgeResize; }

    State m_state;
  };

} // namespace umbriel
