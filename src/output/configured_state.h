#pragma once

#include "output/output_color.h"
#include "output/output_settings.h"
#include "output/page_flip_retry.h"
#include "output/rendered_state_commit.h"

#include <cstdint>
#include <functional>
#include <optional>

struct wlr_output_state;

namespace umbriel {

  class DesktopOutput;
  class PresentationPolicy;
  enum class FormatCommitResult : uint8_t;
  enum class FormatTier : uint8_t;
  struct FormatSequenceResult;

  // Drives an output to its settings with one commit: the geometry, color, bit depth and adaptive sync together,
  // falling back through what the backend rejects.
  class ConfiguredState {
  public:
    enum class Result : uint8_t {
      Failed,
      // A page flip is pending. The next frame applies it.
      Deferred,
      Committed,
    };
    // Renders the output for `state` and commits both.
    using CommitFrame = std::function<RenderedStateCommitResult(const wlr_output_state& state, bool stageGeometry)>;

    ConfiguredState(
        DesktopOutput& output, OutputSettings& settings, OutputColor& color, PresentationPolicy& presentation,
        const RenderDevice& device, CommitFrame commitFrame
    );

    ConfiguredState(const ConfiguredState&) = delete;
    ConfiguredState& operator=(const ConfiguredState&) = delete;

    // Frame-bound color transitions reuse the live geometry instead of staging it.
    [[nodiscard]] Result apply(bool stageGeometry);
    // Applies the state again with the next frame, which may modeset.
    void applyWithNextFrame() { m_retry.defer(false); }
    // Whether the state deferred to this frame stages geometry, or nullopt when nothing is deferred.
    std::optional<bool> takeDeferred() { return m_retry.take(); }

  private:
    // What one attempt stages besides formats.
    struct Staged {
      bool enabled = false;
      bool stageGeometry = false;
      OutputSettings::Geometry geometry{};
      OutputColor::Request color{};
      bool vrrWanted = false;
      bool tryVrr = false;
    };

    Staged stage(wlr_output_state& state, bool stageGeometry);
    FormatSequenceResult commitFormats(wlr_output_state& state, const Staged& staged, bool& deferred);
    FormatCommitResult commit(const wlr_output_state& state, bool stageGeometry, bool& deferred);
    void logSequence(const Staged& staged, const FormatSequenceResult& sequence) const;
    void logApplied(bool enabled) const;

    DesktopOutput& m_output;
    OutputSettings& m_settings;
    OutputColor& m_color;
    PresentationPolicy& m_presentation;
    const RenderDevice& m_device;
    CommitFrame m_commitFrame;
    PageFlipRetry m_retry;
    bool m_modeFallbackWarned = false;
    std::optional<FormatTier> m_vrrDroppedTier;
  };

} // namespace umbriel
