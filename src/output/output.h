#pragma once

#include "output/boundary_frames.h"
#include "output/capture_frames.h"
#include "output/configured_state.h"
#include "output/cursor_plane.h"
#include "output/frame_retry.h"
#include "output/output_backend.h"
#include "output/output_color.h"
#include "output/output_recovery.h"
#include "output/output_settings.h"
#include "output/output_zoom.h"
#include "output/presentation_plot.h"
#include "output/presentation_policy.h"
#include "output/scanout_observer.h"
#include "output/scratch_retirement.h"
#include "scene/desktop_output.h"
#include "scene/output_effects.h"
#include "scene/scene_context.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <wayland-server-core.h>

struct wlr_output;
struct wlr_output_state;
struct wlr_scene_output_state_options;
struct wlr_scene_rect;

namespace umbriel {

  class DesktopFrame;
  class Output;
  struct GreeterHead;
  struct SessionContext;

  // What outputs report to the parts of the compositor above them, and the facts they need from there.
  struct OutputHooks {
    // The mode, scale, power or place in the layout changed. A lock must cover the output again.
    std::function<void(DesktopOutput&)> stateChanged;
    // What outputs advertise changed outside a layout or configuration change.
    std::function<void()> advertisedChanged;
    // A frame that carries the scene was committed, and what became of a commit.
    std::function<void(DesktopOutput&, uint32_t commitSeq)> committed;
    std::function<void(DesktopOutput&, uint32_t commitSeq, bool presented)> presented;
    // The scene on the output is about to be drawn differently.
    std::function<void(DesktopOutput&)> sceneChanging;
    // A frame has been handled, whether or not anything had to be drawn.
    std::function<void(const Output&)> frameHandled;
    // The backend is destroying the output.
    std::function<void(Output&)> destroyed;
    // Cycling an output that keeps refusing frames did not help. The renderer all outputs share is replaced next.
    std::function<void()> rebuildRenderer;

    // Whether a capture on the output reads cursor metadata.
    std::function<bool(const wlr_output*)> cursorRecorded;
    // The name of a compositor overlay on screen, or null.
    std::function<const char*()> visibleOverlay;
    // The opaque cover of a locked session.
    std::function<wlr_scene_rect*()> lockBlank;
    // The display is being handed to the next session.
    std::function<bool()> handingOver;
  };

  // The backend side of a desktop output: one head's resources, and the one place its frames are built and committed.
  // What a frame must look like is decided by its parts.
  class Output : public DesktopOutput {
  public:
    Output(
        const SceneContext& scene, const SessionContext& session, DesktopFrame& desktop, const OutputBackend& backend,
        OutputHooks hooks, wlr_output* output
    );
    ~Output();

    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    // Every desktop output is an Output; lower layers only know the desktop side.
    static Output* from(DesktopOutput* output) { return static_cast<Output*>(output); }

    const OutputSettings& settings() const { return m_settings; }
    OutputColor& color() { return m_color; }
    const OutputColor& color() const { return m_color; }
    PresentationPolicy& presentation() { return m_presentation; }
    const PresentationPolicy& presentation() const { return m_presentation; }
    ScanoutObserver& scanout() { return m_scanout; }
    const ScanoutObserver& scanout() const { return m_scanout; }
    CursorPlane& cursorPlane() { return m_cursorPlane; }
    BoundaryFrames& boundary() { return m_boundary; }
    const CaptureFrames& captures() const { return m_captures; }
    ScratchRetirement& scratch() { return m_scratch; }
    OutputZoom& zoom() { return m_zoom; }

    // Lights the output for the first time and puts it on the desktop, or keeps it off. `greeter` is its place in the
    // saved layout of a login session.
    void start(bool enabled, const GreeterHead* greeter);
    // Every head of a login session is placed, or `applied` is false and each falls back to its own mode.
    void finishGreeterLayout(bool applied);

    // Commits the current settings and moves the output on or off the desktop with them. False, with everything as it
    // was, when the backend refuses.
    [[nodiscard]] bool applySettings();
    void stagePreview(const Config& candidate) { m_settings.stagePreview(candidate, m_color.runtimeSdrWhite()); }
    void stageRollback() { m_settings.stageRollback(); }
    void finishPreview() { m_settings.finishPreview(); }
    void applyDirectScanoutConfig();
    // Cuts or restores power. The output keeps its place on the desktop. A refused restore is tried again until it
    // succeeds or power is cut.
    [[nodiscard]] bool setPowered(bool powered);
    // Whether the display has the power it was asked to have.
    bool powerSettled(bool powered) const { return dpmsOff() == !powered && (!powered || wlr()->enabled); }
    // Turns the display off and on again around a repair, without changing whether it should be on.
    [[nodiscard]] bool cutPower();
    [[nodiscard]] bool restorePower();
    // The session can commit again.
    void sessionActivated() { m_recovery.sessionActivated(); }
    // Commits this custom mode and arranges around it. `refreshMHz` paces frames; 0 keeps the backend's default.
    void applyMode(int width, int height, int refreshMHz = 0);
    // Adopt a successfully committed wlr-output-management state in two phases. Logical state changes first so
    // callbacks cannot revive a disabled output, then layout membership changes after transient UI has been closed
    // safely.
    void adoptEnabled(bool enabled);
    void adoptLayout(int x, int y);

    // The workspaces a slide composites into one frame, for a frame or a capture of it.
    void stageReveal(wlr_scene_output_state_options& options) const;
    // Resumes the slide as separate native animations, for a frame built without that pair.
    void abandonReveal();
    // The last close snapshot drawn here is gone.
    void retireScratch() { m_scratch.request(m_handlingFrame); }

    // Drive all outputs together under a single shutdown deadline. Returns whether this one is done.
    [[nodiscard]] bool advanceHandoff();

#ifdef UMBRIEL_HARNESS
    // Makes the backend refuse the next `count` commits that configure this output. A headless one never does.
    void refuseCommitsForTest(unsigned count) { m_refusals = count; }
    bool takeRefusalForTest() { return m_refusals > 0 && m_refusals-- > 0; }
    // Fails the next `count` frames, or until power is cut.
    void failFramesForTest(unsigned count);
#endif

  private:
    struct FramePlan {
      uint64_t nowMsec = 0;
      bool animating = false;
      bool tearing = false;
      OutputEffects::Frame effects{};
    };
    enum class FrameResult : uint8_t {
      Settled,
      Failed,
      // Only a cursor move was pending, and it waits for the next frame of content.
      CursorDeferred,
    };
    struct Mode {
      int width = 0;
      int height = 0;
      int refreshMHz = 0;
    };

    static void onFrame(wl_listener* listener, void* data);
    static void onRequestState(wl_listener* listener, void* data);
    static void onPresent(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);

    void handleFrame();
    FrameResult drawFrame(const FramePlan& plan);
    bool deferCursorMove(const FramePlan& plan) const;
    bool renderFrame(const FramePlan& plan, bool redraw);
    void followUp(const FramePlan& plan, bool failed);
    ConfiguredState::Result applyConfigured(bool stageGeometry);
    RenderedStateCommitResult commitConfiguredFrame(const wlr_output_state& state, bool stageGeometry);
    void applyDeferredMode();
    void backendModeChanged();
    void handleRequestState(void* data);
    void handlePresent(void* data);
    void handleDestroy();
    void refreshFrame();

    SceneContext m_scene;
    const SessionState& m_session;
    DesktopFrame& m_desktop;
    OutputBackend m_backend;
    OutputHooks m_hooks;
    OutputSettings m_settings;
    OutputColor m_color;
    PresentationPolicy m_presentation;
    ScanoutObserver m_scanout;
    CursorPlane m_cursorPlane;
    FrameRetry m_retry;
    OutputRecovery m_recovery;
    ConfiguredState m_configured;
    BoundaryFrames m_boundary;
    ScratchRetirement m_scratch;
    OutputZoom m_zoom;
    CaptureFrames m_captures;
    PresentationPlot m_plot;
    bool m_handlingFrame = false;
    bool m_committingFrame = false;
    std::optional<Mode> m_deferredMode; // requested while a frame was being committed
#ifdef UMBRIEL_HARNESS
    unsigned m_refusals = 0;
    unsigned m_frameFailures = 0;
#endif

    wl_listener m_frame{};
    wl_listener m_requestState{};
    wl_listener m_present{};
    wl_listener m_destroy{};
  };

} // namespace umbriel
