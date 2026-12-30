#pragma once

#include "config/outputs.h"

#include <array>
#include <memory>
#include <optional>
#include <string>

struct wlr_output_head_v1_state;
struct wlr_output_layout;
struct wlr_output_mode;
struct wlr_output_state;

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class SessionState;
  struct Config;

  // What one output is asked to be: its configured rule, or the candidate or rollback of a preview in its place.
  class OutputSettings {
  public:
    // The mode, scale and transform staged for a commit.
    struct Geometry {
      std::optional<OutputMode> spec; // the mode asked for; empty when the output only gets its preferred one
      wlr_output_mode* stagedMode = nullptr;
      wlr_output_mode* keptLiveMode = nullptr; // left unstaged, since staging it would make the display resync
      bool scaleStaged = false;
      bool scaleConfigured = false;
    };
    // What a rolled back preview restores that no rule holds.
    struct Rollback {
      std::optional<float> sdrWhite;
      bool dpmsOff = false;
    };

    OutputSettings(const DesktopOutput& output, const DesktopOutputs& outputs, const SessionState& session);
    ~OutputSettings();

    OutputSettings(const OutputSettings&) = delete;
    OutputSettings& operator=(const OutputSettings&) = delete;

    // Null when no section matches the output.
    const OutputRule* rule() const;
    bool enabled() const;
    HdrMode hdr() const;
    VrrMode vrr() const;
    int bitDepth() const;
    float sdrWhite() const;
    SdrTransfer sdrTransfer() const;
    SdrGamut sdrGamut() const;
    // Characterization source: "none", "edid", or an ICC file path.
    std::string colorProfile() const;
    bool directScanout() const;
    bool allowTearing() const;

    void stagePreview(const Config& candidate, std::optional<float> runtimeSdrWhite);
    void stageRollback();
    void finishPreview();
    bool previewing() const { return m_preview != nullptr; }
    // Set while a preview is being rolled back.
    const Rollback* rollback() const;

    // Stages the geometry of an output that is to be lit.
    [[nodiscard]] Geometry stage(wlr_output_state& state) const;
    // The staged geometry is live.
    void adopted(const Geometry& geometry);
    // Stages the same on an output-management head that enables this output. The head otherwise copies the live backend
    // state, which a never-lit connector lacks.
    void stageHead(wlr_output_head_v1_state& head) const;
    // The configured position, or where joinLayout would place the output automatically.
    std::array<int, 2> position() const;
    void joinLayout() const;

  private:
    struct Preview;

    const DesktopOutput& m_output;
    const DesktopOutputs& m_outputs;
    const SessionState& m_session;
    std::unique_ptr<Preview> m_preview;
    float m_defaultScale;
    bool m_scaleConfigured = false; // the live scale came from a rule
  };

} // namespace umbriel
