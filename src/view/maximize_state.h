#pragma once

#include "view/floating.h"

#include <cstdint>
#include <optional>
#include <utility>

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {

  class View;
  struct ViewServices;

  // Maximize and maximize-to-edges, by the compositor or by the client once its opening requests have settled.
  class MaximizeState {
  public:
    MaximizeState(View& view, const ViewServices& services);
    ~MaximizeState();

    MaximizeState(const MaximizeState&) = delete;
    MaximizeState& operator=(const MaximizeState&) = delete;

    void handleRequest();
    // The state alone, for a window whose size the caller configures. `present` as in RuleEffects::apply().
    void setState(bool maximized, bool present = true);
    bool toEdges() const { return m_toEdges; }
    bool floatingMaximized() const { return m_floatingMaximized; }
    // A pointer drop that maximizes a float keeps the box the window had before the drag as its restore box, the way a
    // region placement does. False when the window cannot hold a placement.
    bool setForDrop(std::optional<FloatingPoint> restoreOrigin, bool toEdges);
    void setToEdges(bool maximized, bool animate = true, bool reveal = true);
    void toggleToEdges();
    // Compositor-driven maximize toggle (keybind). A floating window fills its
    // output's usable area and restores to the box it had before; tiled windows
    // toggle their column's full-width state.
    void toggle();
    // Shared target policy for client maximize, title bars, and pointer gestures.
    // Tiled and stacking windows honor client_maximize; other floats use normal
    // maximize. The caller supplies the direction for toggles.
    void setLikeClientRequest(bool maximized);
    // Restore a floating maximized window to its saved box before a pointer
    // move takes ownership of its position.
    void restoreForMove();
    // Leave maximized or edges-maximized state without restoring the pre-maximize
    // box: the caller assigns its own size next. Floating windows only; tiled
    // windows clear their full-width state through the layout.
    void dropForResize();
    void set(bool maximized, bool animate = true);

    // Forgets every maximize without restoring a size.
    void reset();
    void dropFloating() { m_floatingMaximized = false; }
    // Fullscreen covers a maximize-to-edges, and returns to it unless `apply` leaves the final state to the caller.
    void resumeToEdgesLater() { m_restoreToEdges = true; }
    void resumeToEdges(bool apply);
    void restoreOnTile(bool maximize) { m_remaximizeOnTile = maximize; }
    bool takeTileRestore() { return std::exchange(m_remaximizeOnTile, false); }
    // Client requests count only once the opening layout has reached the client.
    void windowMapped();
    void windowUnmapped();
    void commitApplied();

  private:
    static void onAcceptRequests(void* data);
    void cancelAcceptIdle();

    View& m_view;
    wl_event_loop* m_loop;

    // Saved client state commonly requests maximization while the surface is
    // opening. Layout policy owns that transition; later requests are valid.
    bool m_acceptRequests = false;
    // With honor_restored_maximize off, suppress a restored maximize re-assert
    // only through the first root commit after the opening gate.
    bool m_consumeRestored = false;
    wl_event_source* m_acceptIdle = nullptr;
    // Configure serial whose acknowledgement opens the gate when one was outstanding after the map dispatch.
    std::optional<uint32_t> m_acceptSerial;
    bool m_floatingMaximized = false;
    bool m_toEdges = false;
    bool m_restoreToEdges = false;
    // Set when a maximized tile leaves the layout, and by maximize toggles while it floats: re-tiling maximizes again.
    bool m_remaximizeOnTile = false;
  };

} // namespace umbriel
