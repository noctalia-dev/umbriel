#pragma once

#include "core/animated_value.h"
#include "overview/card_layout.h"
#include "overview/landing.h"
#include "overview/spread_geometry.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

struct wlr_scene_tree;

namespace umbriel {

  class DesktopOutput;
  class FocusManager;
  class OutputPresentation;
  class OverviewCard;
  class OverviewStage;
  class ScratchpadManager;
  class View;
  class Workspace;
  class WorkspaceStrip;
  struct OverviewHooks;

  // The window spread: every window at once in a grid, over the shrunken wallpaper and beside a strip of workspaces.
  // Exists while that mode is open. Selecting and dragging a card stay local to it; closing it is up to the overview.
  class Spread {
  public:
    // `invoking` is the output it was opened on, where gathered windows land.
    Spread(
        OverviewStage& stage, FocusManager& focus, ScratchpadManager& scratchpads, const OverviewHooks& hooks,
        DesktopOutput& invoking
    );
    ~Spread();
    Spread(const Spread&) = delete;
    Spread& operator=(const Spread&) = delete;

    // One unclipped tree for cards from every output; backgrounds stay clipped to their own.
    wlr_scene_tree* cardTree() const { return m_tree; }
    void raiseCards() const;
    void addOutput(OutputPresentation& output);
    // Parent of the strip miniatures on an output, or null without a strip.
    wlr_scene_tree* miniatureTree(const OutputPresentation& output) const;
    // The card is going away.
    void forget(const OverviewCard& card);

    View* selected() const { return m_selected; }
    void startOn(View* view) { m_selected = view; }
    // The cards in the grid, in visual row order.
    std::span<OverviewCard* const> order() const { return m_order; }
    bool includes(const OverviewCard& card) const;
    DesktopOutput& landingOutput(const OverviewCard& card) const;
    bool drags(const OverviewCard& card) const { return &card == m_dragCard; }
    bool dragging() const { return m_dragCard != nullptr; }
    // A press is held, dragging or not.
    bool pressed() const;
    bool closePressedOn(const OverviewCard& card) const { return m_closePressed && &card == m_pressCard; }

    // Windows, workspaces or the space for them changed: the next layout arranges the grid again.
    void invalidate() { m_dirty = true; }
    // The next layout has to measure how far edges travel before any motion can end early.
    void invalidateTravel();
    void beginLayout();
    CardPose pose(OverviewCard& card, const PreviewMetrics& metrics);
    // The scale the card was last posed at.
    double scale(const OverviewCard& card) const;
    void layoutOutput(OutputPresentation& output, const PreviewMetrics& metrics);
    void layoutMiniature(OverviewCard& card, const PreviewMetrics& metrics, bool focused) const;
    void finishLayout();

    bool animating() const { return m_reflow.animating(); }
    bool tick(double nowMsec) { return m_reflow.tick(nowMsec); }
    void finishSpringTail();
    // Whether the measured travel still describes the cells the cards move between.
    bool settledCells() const { return !m_dirty && m_dragCard == nullptr; }
    // Physical pixels the fastest edge moves over `span` of the overview's progress.
    double zoomTravelPixels(double span) const;

    [[nodiscard]] std::optional<OverviewLanding> handleButton(uint32_t button, bool pressed, double lx, double ly);
    // `moved` is false for a refresh under a stationary pointer, which must not steal the selection from the keyboard.
    void handleMotion(double lx, double ly, bool moved);
    OverviewKeyResult handleKey(uint32_t keysym);
    // Ends a card drag, moving its window to `target` when that is another workspace.
    void endDrag(Workspace* target);
    void dropPresses();

  private:
    // Fully open endpoints, before desktop zoom or pointer translation.
    struct Reflow {
      wlr_fbox from{};
      wlr_fbox current{};
    };
    struct Slot {
      SpreadBox cell{};
      Reflow reflow;
      double scaleFrom = 1.0;
      double fittedScale = 1.0;
      double scale = 1.0;
      bool included = true;
    };
    struct OutputSpread {
      OutputPresentation* output = nullptr;
      Reflow inset;
      std::unique_ptr<WorkspaceStrip> strip;
    };

    void arrange();
    void select(OverviewCard* card);
    void step(uint32_t keysym);
    OutputSpread& spreadOn(const OutputPresentation& output);
    const OutputSpread& spreadOn(const OutputPresentation& output) const;
    // The strip's tiles and the usable box left for the grid; the whole usable box without a strip.
    SpreadStrip stripLayout(const OutputSpread& spread, const PreviewMetrics& metrics) const;
    // The wallpaper's fully open endpoint.
    SpreadBox insetBox(const OutputSpread& spread, const PreviewMetrics& metrics) const;
    SpreadBox cardOrigin(const OverviewCard& card) const;
    wlr_fbox project(Reflow& reflow, const wlr_fbox& desktop, const wlr_fbox& target, double scale, double progress);
    Workspace* stripTileAt(double lx, double ly) const;

    OverviewStage& m_stage;
    FocusManager& m_focus;
    ScratchpadManager& m_scratchpads;
    const OverviewHooks& m_hooks;
    DesktopOutput& m_invoking;
    wlr_scene_tree* m_tree = nullptr;
    std::vector<OutputSpread> m_outputs;
    std::unordered_map<const OverviewCard*, Slot> m_slots;
    bool m_dirty = true;
    View* m_selected = nullptr;
    std::vector<OverviewCard*> m_order;
    size_t m_columns = 0;
    AnimatedValue m_reflow{1.0};
    // Maximum physical edge travel measured alongside the aligned endpoints during layout.
    double m_zoomPixels = 0;
    double m_reflowPixels = 0;

    // Where a press began. A card press may become a drag.
    double m_pressX = 0;
    double m_pressY = 0;
    OverviewCard* m_pressCard = nullptr;
    bool m_closePressed = false;
    bool m_backgroundPressed = false;
    // Compared by identity only: a pruned row may leave these dangling until the next motion.
    Workspace* m_pressWorkspace = nullptr;
    Workspace* m_hoverWorkspace = nullptr;
    // Card following the pointer toward a strip tile.
    OverviewCard* m_dragCard = nullptr;
    double m_dragX = 0;
    double m_dragY = 0;
  };

} // namespace umbriel
