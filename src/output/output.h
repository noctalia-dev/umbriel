#pragma once

#include "output/colorimetry.h"
#include "output/cursor_plane_pace.h"
#include "output/direct_scanout.h"
#include "output/frame_schedule.h"
#include "output/hdr_metadata.h"
#include "output/hdr_transition.h"
#include "output/page_flip_retry.h"
#include "output/panel_profile.h"
#include "output/scanout_surface.h"
#include "output/session_handoff.h"
#include "output/vrr_transition.h"
#include "scene/desktop_output.h"
#include "scene/effect_audio.h"
#include "scene/effect_selection.h"
#include "scene/live_effect_uniforms.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <wayland-server-core.h>

struct wlr_gamma_control_v1;
struct wlr_output;
struct wlr_output_state;
struct wlr_output_head_v1_state;
struct wlr_buffer;
struct wlr_output_layout_output;
struct wlr_scene_rect;
struct wlr_scene_output;
struct wlr_scene_output_state_options;
struct wlr_scene_optimized_blur;
struct wlr_scene_tree;
struct wlr_surface;

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  enum class FormatCommitResult : uint8_t;
  enum class FormatTier : uint8_t;
  enum class HdrMode;
  enum class SdrGamut;
  enum class SdrTransfer;
  class OutputZoom;
  class Server;
  class View;
  class WorkspaceGroup;
  struct OutputIdentity;
  struct Config;
  struct OutputRule;

  // The backend side of a desktop output: modes, color, effects and frame commits.
  class Output : public DesktopOutput {
  public:
    Output(Server& server, wlr_output* output);
    ~Output();

    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    // Every desktop output is an Output; lower layers only know the desktop side.
    static Output* from(DesktopOutput* output) { return static_cast<Output*>(output); }
    // Binds the output to the server's renderer and the allocator its GPU needs.
    void initRender();
    // Drive all outputs together under a single shutdown deadline.
    [[nodiscard]] bool advanceHandoff();
    void finishHandoff();
    void placeStartupFrame(const wlr_output_state* pending = nullptr) const;
    void finishGreeterLayout(bool applied);
    struct FrameMaskDeleter {
      wlr_scene_node* wallpaper = nullptr;
      wlr_scene_node* backdrop = nullptr;
      void operator()(wlr_scene_rect* mask) const;
    };
    using FrameMask = std::unique_ptr<wlr_scene_rect, FrameMaskDeleter>;
    // Keep the opaque mask and any public wallpaper above it through the commit.
    FrameMask createConfiguredFrameMask(const wlr_output_state& state) const;
    // Resumes a workspace slide as separate native animations, for a frame built without the pair the reveal
    // composites.
    void abandonReveal();
    void applyWorkspaceReveal(wlr_scene_output_state_options& options) const;
    // True from the moment any view starts entering fullscreen until its client
    // has committed the exit. Output-wide fullscreen policies such as HDR and
    // VRR must cover both transitions.
    bool hasFullscreenView(const View* ignored = nullptr) const;
    // Like hasFullscreenView, but across every workspace of this output, active or not.
    bool hasFullscreenViewOnAnyWorkspace() const;
    void arrangeLayers();
    // Asks for a frame on behalf of persistent effects.
    void scheduleEffectFrame();
    void scheduleAudioFrame();
    void scheduleLiveUniformsFrame();
    // Pushes the effect capture policy and the screen and cursor presets to this output's scene. Detached while
    // effects are suspended; the instances are visible only while the output is enabled.
    void applyOutputEffects();
    EffectSlot& screenEffectSlot() { return m_screenEffectSlot; }
    const EffectSlot& screenEffectSlot() const { return m_screenEffectSlot; }
    OutputZoom& zoom() { return *m_zoom; }
    // Captures are released only by a built frame: asks for one when the last frame kept effects out of a capture.
    void scheduleEffectCaptureRelease();
    // Drawn frames that advanced persistent effects' time.
    uint64_t effectFrames() const { return m_effectFrames; }
    // Effect instances on this output that need frames of their own.
    unsigned effectEligible() const;
    void onGammaChanged(wlr_gamma_control_v1* control);
    [[nodiscard]] bool applyOutputState();
    void stagePreview(const Config& candidate);
    void stageRollback();
    void finishPreview();
    // Adopt a successfully committed wlr-output-management state in two
    // phases. Logical state changes first so callbacks cannot revive a
    // disabled output, then layout membership changes after transient UI has
    // been closed safely.
    void adoptOutputManagerEnabled(bool enabled);
    void applyOutputManagerLayout(int x, int y);
    // Stage the configured mode, scale, transform and position on an
    // output-management head that enables this output. The head otherwise
    // copies the live backend state, which a never-lit connector lacks.
    void stageConfiguredHead(wlr_output_head_v1_state& head) const;
    [[nodiscard]] bool setPowered(bool powered);
    bool configuredEnabled() const;
    HdrMode hdrMode() const;
    bool hdrRequested() const;
    bool hdrActive() const;
    bool automaticHdrAvailable() const;
    bool bitDepthActive() const;
    const std::string& hdrFallbackReason() const { return m_hdrFallbackReason; }
    float configuredSdrWhite() const;
    float sdrWhite() const;
    SdrTransfer configuredSdrTransfer() const;
    SdrGamut configuredSdrGamut() const;
    // Configured characterization source: "none", "edid", or an ICC file path.
    std::string configuredColorProfile() const;
    const PanelProfile& panelProfile() const { return m_panelProfile; }
    // The supplied transform frames must carry while SDR gamut mapping is
    // staged: the frame paths' sdrGamutStaged decision, exposed for frame
    // builders outside Output (the output-management test-frame path).
    wlr_color_transform* stagedSdrGamutTransform() const;
    bool sdrCalibrationStaged() const { return m_panelProfile.calibrated() && stagedSdrGamutTransform() != nullptr; }
    void setRuntimeSdrWhite(float nits);
    int configuredBitDepth() const;
    const std::string& bitDepthFallbackReason() const { return m_bitDepthFallbackReason; }
    bool configuredDirectScanoutEnabled() const;
    bool configuredTearingAllowed() const;
    bool tearingRequested() const;
    bool lastCommitTearing() const { return m_lastCommitTearing; }
    const std::optional<uint32_t>& lastPresentationFlags() const { return m_lastPresentationFlags; }
    const std::optional<bool>& lastPresentationPresented() const { return m_lastPresentationPresented; }
    std::optional<bool> lastPresentationVsync() const;
    const std::string& tearingFallbackReason() const { return m_tearingFallbackReason; }
    // The latest scene buffer accepted by the backend, independently of the log's settling interval.
    const DirectScanoutState& directScanout() const { return m_directScanout.current(); }
    const DirectScanoutTracker& directScanoutTracker() const { return m_directScanout; }
    // Observe only the scene state submitted by this attempt. Commit events also cover successful child commits
    // when a grouped output transaction later fails on another backend.
    class SceneCommit {
    public:
      SceneCommit(Output& output, const wlr_output_state& state);
      ~SceneCommit();
      SceneCommit(const SceneCommit&) = delete;
      SceneCommit& operator=(const SceneCommit&) = delete;

    private:
      static void onCommit(wl_listener* listener, void* data);
      Output& m_output;
      wlr_buffer* m_buffer = nullptr;
      DirectScanoutState m_state;
      ScanoutSurface m_surface;
      wl_listener m_commit{};
    };
    bool tearingEligible(View* view) const;
    View* tearingCandidate() const;
    void resetTearingState();
    void applyDirectScanoutConfig();
    void applyCursorConfig();
#ifdef UMBRIEL_HARNESS
    // Harness-only: synthesize the plane sample a headless backend cannot produce.
    void setSyntheticPlaneCursorForTest(
        double x, double y, bool visible, std::uintptr_t image, int width, int height, int hotspotX, int hotspotY
    );
#endif
    // True only for sessions needing separate cursor metadata
    bool needsCursorCapturePacing() const;
    // Re-evaluate fullscreen-controlled VRR after a view or workspace changes.
    void updateVrr();
    // Re-evaluate automatic HDR after surface color, fullscreen, visibility,
    // or output membership changes.
    void updateHdr();
    void forgetHdrView(const View* view);
    bool shouldDeferScratchRetirement() const;
    void scheduleScratchRetirement();
    void scheduleFullFrame();
    // Commit this custom mode and arrange around it. `refreshMHz` paces frames; 0 keeps the backend's default.
    void applyMode(int width, int height, int refreshMHz = 0);
    void handleExternalConfigChange();

  private:
    bool audioPending() const;
    // Flushed at the top of handleFrame, in Dirty declaration order: layer arrange defines the usable area, which the
    // layout depends on, which the chrome over it depends on.
    void flushDirty();

    static void onFrame(wl_listener* listener, void* data);
    static void onRequestState(wl_listener* listener, void* data);
    static void onPresent(wl_listener* listener, void* data);
    static void onBackgroundUpdate(wl_listener* listener, void* data);
    static void onBackgroundPopupUpdate(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static int onStartupFrameTimeout(void* data);
    static int onFrameRetryTimer(void* data);
    static int onEffectFrameTimer(void* data);
    static int onDirectScanoutTimer(void* data);

    void clearStartupFrame();
    void handleFrame();
    // Damage transitions needed by cursor-metadata capture. Return true only for deferrable motion.
    bool sampleCursorPlaneMotion(CursorPlaneState& previous);
    void updateFullscreenStack();
    bool fullscreenCoversOutput() const;
    void handleRequestState(void* data);
    void handlePresent(void* data);
    void handleDestroy();
    // Full configuration stages geometry. Frame-bound HDR transitions reuse
    // the live geometry and carry a freshly rendered scene buffer.
    [[nodiscard]] bool applyConfiguredState(bool stageGeometry = true);
    // Render and commit a staged configured state; sets `deferredForPageFlip` when the commit waits for a page flip.
    FormatCommitResult
    commitConfiguredFrame(const wlr_output_state& state, bool stageGeometry, bool* deferredForPageFlip);
    bool autoHdrEligible(const View* view) const;
    View* findAutoHdrCandidate() const;
    bool configuredVrrEnabled() const;
    void setHdrFallbackReason(std::string_view reason);
    void setBitDepthFallbackReason(std::string_view reason);
    void updateSceneSdrWhite();
    void updateSceneHdrWhitePoint(wlr_gamma_control_v1* control);
    void armFrameRetry();
    void armScratchRetirementIdle();
    DirectScanoutState builtDirectScanout(ScanoutSurface& candidate) const;
    void recordDirectScanout(const DirectScanoutState& state, uint32_t commitSeq);
    void armEffectFrame(uint64_t nowMsec);
    bool liveUniformsPending() const;
    // Render locks other than this output's animation lock.
    int externalRenderLocks() const;
    // A capture holding `captureLocks` must see frames without in-place effects.
    bool effectCapturePending(int captureLocks) const;
    bool captureExclusionPending(int captureLocks) const;
    void disarmEffectFrame();
    wlr_output_layout_output* addToLayout();
    // The configured position, or where addToLayout would place the output automatically.
    std::array<int, 2> configuredPosition() const;
    void arrangeLayer(wlr_scene_tree* tree, const wlr_box* fullArea, wlr_box* usableArea, bool exclusive);
    void updateHdrAvailability(bool activationRejected = false);

    Server* m_server = nullptr;
    struct Preview;
    std::unique_ptr<Preview> m_preview;
    const OutputRule* outputRule() const;
    WorkspaceGroup* workspaceGroup() const;
    float m_defaultScale = 1.0F;
    std::optional<HdrStaticMetadata> m_hdrStaticMetadata;
    std::optional<float> m_runtimeSdrWhite;
    PanelProfile m_panelProfile;
    StartupFrame m_startupFrame;
    wl_event_source* m_startupFrameTimer = nullptr;
    bool m_pendingGreeterFrame = false;

    bool m_inFrame = false;
    bool m_handlingFrame = false;
    bool m_hasDeferredMode = false;
    bool m_gammaDirty = false;
    bool m_vrrPending = false; // a VRR change waiting for the next frame commit
    bool m_softwareCursorLocked = false;
    bool m_animationRenderLocked = false;
    CursorPlaneState m_lastCursorPlane{};
    VrrCursorPacing m_vrrCursorPacing;
#ifdef UMBRIEL_HARNESS
    std::optional<CursorPlaneState> m_syntheticPlaneCursor;
#endif
    bool m_modeFallbackWarned = false;
    std::optional<FormatTier> m_vrrDroppedTier;
    bool m_fullscreenHdrRequested = false;
    HdrTransition m_hdrTransition;
    VrrTransition m_vrrTransition;
    PageFlipRetry m_pageFlipRetry; // deferred apply while a page-flip is pending
    // Retain an activation rejection until an explicit output reconfiguration
    // probes support again. Ordinary SDR frames must not re-advertise it.
    bool m_hdrAvailable = false;
    bool m_lastCommitTearing = false;
    bool m_firstPresented = false;
    std::optional<uint32_t> m_handoffCommit;
    std::optional<bool> m_handoffPresented;
    bool m_trackingPresentation = false;
    // Cadence of the last presented frame, which places this output's animation samples on its vblanks. 0 while
    // unknown, including under adaptive sync, whose refresh varies.
    bool m_appliedConfiguredScale = false;
    wl_event_source* m_frameRetryTimer = nullptr;
    unsigned m_failedFrameCommits = 0; // frame commits failed in a row; paces armFrameRetry()
    wl_event_source* m_effectFrameTimer = nullptr;
    wl_event_source* m_directScanoutTimer = nullptr;
    bool m_scratchRetirementPending = false;
    wl_event_source* m_scratchRetirementIdle = nullptr;
    DirectScanoutTracker m_directScanout;
    ScanoutSurface m_scanoutSurface;
    uint64_t m_lastEffectFrameMsec = 0;
    bool m_effectFrameDue = false;
    bool m_effectFrameArmed = false;
    EffectSlot m_screenEffectSlot;
    std::unique_ptr<OutputZoom> m_zoom;
    EffectAudio m_effectAudio{}; // bands and availability latched at the last effect frame
    uint64_t m_effectFrames = 0;
    bool m_outputEffectsTimed = false; // a visible screen or cursor instance here reads umbriel_time
    std::optional<LiveEffectUniforms> m_effectLiveUniforms; // values latched for the selected screen program
    char m_cursorEffectOwner{};        // ledger identity of the cursor slot; the screen slot uses `this`
    bool m_effectCaptureBuilt = false; // the last built frame had an effect capture pending
    View* m_autoHdrOwner = nullptr;
    std::string m_hdrFallbackReason;
    std::string m_tearingFallbackReason;
    std::string m_bitDepthFallbackReason;
    std::optional<bool> m_lastPresentationPresented;
    std::optional<uint32_t> m_lastPresentationFlags;
    uint32_t m_trackedPresentationCommitSeq = 0;
#ifdef TRACY_ENABLE
    const char* m_tracyIntervalPlot = nullptr;
    const char* m_tracyVblankPlot = nullptr;
    int64_t m_tracyLastPresentNs = 0;
    unsigned m_tracyLastPresentSeq = 0;
#endif
    TearingCommitRecovery m_tearingRecovery;
    int m_deferredWidth = 0;
    int m_deferredHeight = 0;
    int m_deferredRefresh = 0;

    wl_listener m_frame{};
    wl_listener m_requestState{};
    wl_listener m_present{};
    wl_listener m_backgroundUpdate{};
    wl_listener m_backgroundPopupUpdate{};
    wl_listener m_destroy{};
  };

} // namespace umbriel
