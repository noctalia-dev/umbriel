#pragma once

#include "core/animatable.h"
#include "core/animated_value.h"
#include "core/session_context.h"
#include "overview/preview_context.h"
#include "scene/surface_shadow.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_buffer;
struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace umbriel {

  class DesktopOutput;
  class FocusManager;
  class View;
  class ViewRegistry;
  class WindowMirror;
  struct OverviewHooks;

  // The held-modifier window list drawn over the desktop: a provisional selection in most recently used order,
  // committed when the modifiers are let go. The overview routes input and window changes here while it is open, so
  // apart from the queries, cycle() and cancel(), every call needs isOpen().
  class WindowSwitcher : public Animatable {
  public:
    // `takeInput` is asked before every step: false while something else has a claim on the session's input. It makes
    // room for a switcher about to open.
    WindowSwitcher(
        const SessionContext& session, const PreviewContext& context, const ViewRegistry& views, FocusManager& focus,
        const OverviewHooks& hooks, std::function<bool()> takeInput
    );
    ~WindowSwitcher() override;
    WindowSwitcher(const WindowSwitcher&) = delete;
    WindowSwitcher& operator=(const WindowSwitcher&) = delete;

    bool isOpen() const { return m_state != nullptr; }
    bool hovering() const { return isOpen() && m_state->hover != nullptr; }
    // The modifiers whose release picks the selected window.
    uint32_t heldModifiers() const { return isOpen() ? m_state->held : 0; }
    // True while a tile mirrors `view`, so its client must keep drawing.
    bool presentsLive(const View* view) const;

    // Opens the switcher, or steps the open one unless `openOnly`.
    void cycle(bool reverse, bool hold, uint32_t modifiers, std::string_view scope = {}, bool openOnly = false);
    void cancel();
    // Closes and focuses `target`, or the window focused before when null.
    void finish(View* target);
    void modifiersChanged(uint32_t modifiers);

    // Lists the windows again, without `removed`.
    void refresh(const View* removed = nullptr);
    void refreshIcons(const View* changed);
    void onPresentationChanged(const View* view);

    bool handleKey(uint32_t keysym);
    void handleButton(uint32_t button, bool pressed, double lx, double ly);
    void handleMotion(double lx, double ly);
    void handleAxisNotch(bool vertical, double direction);
    void handleTouchpadAxis(bool vertical, double delta);

    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override;
    bool animatesOn(const DesktopOutput* output) const override;

  private:
    // Only the currently displayed slots own mirrors. Their addresses stay stable for the mirror callbacks.
    struct Tile {
      ~Tile();
      View* view = nullptr;
      wlr_scene_tree* tree = nullptr;
      // Parent of the mirrored surfaces; null in the icon style.
      wlr_scene_tree* surfaceTree = nullptr;
      std::unique_ptr<WindowMirror> mirror;
      wlr_box box{}; // preview area within the tile
      SurfaceShadow shadow;
      wlr_scene_rect* frame = nullptr;
      wlr_scene_rect* fill = nullptr;
      wlr_scene_buffer* icon = nullptr;
      wlr_scene_buffer* title = nullptr;
      wlr_scene_buffer* subtitle = nullptr;
      wlr_scene_buffer* close = nullptr;
      wlr_scene_rect* minimized = nullptr;
      std::string titleText, subtitleText;
      int captionWidth = 0;
      wlr_scene_buffer* fallback = nullptr;
      wlr_box target{}, closeBox{};
      wlr_fbox from{}, to{}, current{};
      int depth = 0;
    };
    struct State {
      ~State();
      // Set once the list turned out not to be empty and the switcher took over input.
      bool shown = false;
      DesktopOutput* output = nullptr;
      View* original = nullptr;
      View* hover = nullptr;
      View* pressed = nullptr;
      bool closePressed = false;
      bool allOutputs = true;
      bool workspaceOnly = false;
      uint32_t held = 0;
      bool pendingLayout = false;
      double scroll = 0;
      std::vector<View*> windows;
      size_t selected = 0;
      size_t firstRow = 0;
      wlr_scene_tree* tree = nullptr;
      wlr_scene_rect* scrim = nullptr;
      wlr_scene_rect* panel = nullptr;
      wlr_scene_buffer* count = nullptr;
      wlr_box panelBox{};
      std::vector<std::unique_ptr<Tile>> tiles;
      AnimatedValue motion;
      double motionPixels = 0;
    };

    void select(int direction, bool byRow = false);
    void layout();
    void present();
    void layoutPreview(Tile& tile);
    void presentChild(const Tile& tile, wlr_scene_node* node, const wlr_box& box);
    void presentLabel(const Tile& tile, wlr_scene_buffer* label);
    void updateTile(Tile& tile);
    Tile* tileAt(double lx, double ly) const;
    void hover(Tile* tile);

    SessionContext m_session;
    PreviewContext m_context;
    const ViewRegistry& m_views;
    FocusManager& m_focus;
    const OverviewHooks& m_hooks;
    std::function<bool()> m_takeInput;
    std::unique_ptr<State> m_state;
  };

} // namespace umbriel
