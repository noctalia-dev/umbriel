#include "output/output_settings.h"

#include "config/config.h"
#include "config/resolve_outputs.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "core/session_state.h"
#include "output/mode_selection.h"
#include "output/output.h"
#include "scene/desktop_outputs.h"
#include "wlr.h"

#include <climits>

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    // Nested outputs take their size from the host and stage no mode.
    struct ModeChoice {
      std::optional<OutputMode> spec;
      wlr_output_mode* mode = nullptr;
      bool custom = false;
    };

    ModeChoice chooseMode(wlr_output* output, const OutputRule* rule, bool login) {
      ModeChoice choice;
      if (wlr_output_is_wl(output)) {
        return choice;
      }
      if (rule != nullptr && rule->mode) {
        choice.spec = rule->mode;
        choice.mode = selectOutputMode(output, *rule->mode);
        choice.custom = choice.mode == nullptr && rule->mode->target == OutputModeTarget::None;
      } else if (login) {
        choice.mode = loginOutputMode(output);
        // Keep the preferred mode as a fallback if the backend rejects the inherited timing.
        if (choice.mode != nullptr && choice.mode != wlr_output_preferred_mode(output)) {
          choice.spec = OutputMode{choice.mode->width, choice.mode->height, choice.mode->refresh};
        }
      } else {
        choice.mode = wlr_output_preferred_mode(output);
      }
      return choice;
    }

    // Staging any mode, even the live one, makes wlroots request ALLOW_MODESET, which makes the display resync.
    wlr_output_mode* keepLiveModeOrStage(wlr_output_state& state, const wlr_output& output, wlr_output_mode* mode) {
      if (!liveModeMatches(output, mode)) {
        wlr_output_state_set_mode(&state, mode);
        return nullptr;
      }
      kLog.info("output '{}': keeping live mode {}x{}@{}mHz", output.name, mode->width, mode->height, mode->refresh);
      return mode;
    }
  } // namespace

  struct OutputSettings::Preview {
    OutputRule proposed;
    OutputRule previous;
    std::optional<int> automaticX;
    Rollback rollback;
    bool scaleConfigured = false;
    bool restoring = false;
  };

  OutputSettings::OutputSettings(
      const DesktopOutput& output, const DesktopOutputs& outputs, const SessionState& session
  )
      : m_output(output), m_outputs(outputs), m_session(session), m_defaultScale(output.wlr()->scale) {}

  OutputSettings::~OutputSettings() = default;

  const OutputRule* OutputSettings::rule() const {
    if (m_preview) {
      return m_preview->restoring ? &m_preview->previous : &m_preview->proposed;
    }
    return findOutputRule(config(), m_output.identity());
  }

  bool OutputSettings::enabled() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->enabled : outputCanAutoEnable(m_output.wlr());
  }

  HdrMode OutputSettings::hdr() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->hdr : HdrMode::Off;
  }

  VrrMode OutputSettings::vrr() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->vrr : VrrMode::Disabled;
  }

  int OutputSettings::bitDepth() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->bitDepth : 8;
  }

  float OutputSettings::sdrWhite() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->sdrWhite : 203.0F;
  }

  SdrTransfer OutputSettings::sdrTransfer() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->sdrTransfer : SdrTransfer::Gamma22;
  }

  SdrGamut OutputSettings::sdrGamut() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->sdrGamut : SdrGamut::Native;
  }

  std::string OutputSettings::colorProfile() const {
    const OutputRule* active = rule();
    return active != nullptr ? active->colorProfile : "none";
  }

  bool OutputSettings::directScanout() const {
    const OutputRule* active = rule();
    return active == nullptr || active->directScanout;
  }

  bool OutputSettings::allowTearing() const {
    const OutputRule* active = rule();
    return active != nullptr && active->allowTearing;
  }

  void OutputSettings::stagePreview(const Config& candidate, std::optional<float> runtimeSdrWhite) {
    const wlr_output& live = *m_output.wlr();
    auto preview = std::make_unique<Preview>();
    auto& previous = preview->previous;
    if (const auto* active = rule()) {
      previous = *active;
    }
    if (const auto* next = findOutputRule(candidate, m_output.identity())) {
      preview->proposed = *next;
    } else {
      preview->proposed.enabled = outputCanAutoEnable(m_output.wlr());
    }
    if (previous.transform && !preview->proposed.transform) {
      preview->proposed.transform = WL_OUTPUT_TRANSFORM_NORMAL;
    }

    // Output management may have changed the live desktop since the last reload (output/preview).
    previous.enabled = m_output.desktopEnabled();
    previous.scale = live.scale;
    previous.transform = live.transform;
    if (live.width > 0 && live.height > 0) {
      previous.mode = OutputMode{live.width, live.height, live.refresh};
    }
    previous.position.reset();
    if (const auto* placed = wlr_output_layout_get(m_outputs.layout(), m_output.wlr())) {
      if (placed->auto_configured) {
        preview->automaticX = placed->x;
      } else {
        previous.position = {placed->x, placed->y};
      }
    }
    preview->scaleConfigured = m_scaleConfigured;
    preview->rollback = {.sdrWhite = runtimeSdrWhite, .dpmsOff = m_output.dpmsOff()};
    m_preview = std::move(preview);
  }

  void OutputSettings::stageRollback() { m_preview->restoring = true; }

  void OutputSettings::finishPreview() {
    if (m_preview->restoring) {
      m_scaleConfigured = m_preview->scaleConfigured;
    }
    m_preview.reset();
  }

  const OutputSettings::Rollback* OutputSettings::rollback() const {
    return m_preview != nullptr && m_preview->restoring ? &m_preview->rollback : nullptr;
  }

  OutputSettings::Geometry OutputSettings::stage(wlr_output_state& state) const {
    const wlr_output& live = *m_output.wlr();
    const OutputRule* active = rule();
    if (active != nullptr && active->mode && wlr_output_is_wl(m_output.wlr())) {
      kLog.info("output '{}': mode is ignored in nested sessions", live.name);
    }
    const ModeChoice choice = chooseMode(m_output.wlr(), active, m_session.login());
    Geometry geometry{.spec = choice.spec, .stagedMode = choice.spec ? choice.mode : nullptr};
    if (choice.mode != nullptr) {
      geometry.keptLiveMode = keepLiveModeOrStage(state, live, choice.mode);
    } else if (choice.custom) {
      wlr_output_state_set_custom_mode(&state, choice.spec->width, choice.spec->height, choice.spec->refreshMHz);
    }

    geometry.scaleConfigured = active != nullptr && active->scale.has_value();
    if (geometry.scaleConfigured) {
      wlr_output_state_set_scale(&state, static_cast<float>(*active->scale));
      geometry.scaleStaged = true;
    } else if (m_scaleConfigured) {
      wlr_output_state_set_scale(&state, m_defaultScale);
      geometry.scaleStaged = true;
    }
    if (active != nullptr && active->transform) {
      wlr_output_state_set_transform(&state, static_cast<wl_output_transform>(*active->transform));
    }
    return geometry;
  }

  void OutputSettings::adopted(const Geometry& geometry) {
    if (geometry.scaleStaged) {
      m_scaleConfigured = geometry.scaleConfigured;
    }
  }

  void OutputSettings::stageHead(wlr_output_head_v1_state& head) const {
    const OutputRule* active = rule();
    const ModeChoice choice = chooseMode(m_output.wlr(), active, m_session.login());
    if (choice.mode != nullptr) {
      head.mode = choice.mode;
    } else if (choice.custom) {
      head.mode = nullptr;
      head.custom_mode.width = choice.spec->width;
      head.custom_mode.height = choice.spec->height;
      head.custom_mode.refresh = choice.spec->refreshMHz;
    }
    if (active != nullptr && active->scale) {
      head.scale = static_cast<float>(*active->scale);
    } else if (m_scaleConfigured) {
      head.scale = m_defaultScale;
    }
    if (active != nullptr && active->transform) {
      head.transform = static_cast<wl_output_transform>(*active->transform);
    }
    const std::array<int, 2> placed = position();
    head.x = placed[0];
    head.y = placed[1];
  }

  std::array<int, 2> OutputSettings::position() const {
    const OutputRule* active = rule();
    if (active != nullptr && active->position) {
      return *active->position;
    }
    // Where wlr_output_layout_add_auto would place it: right of the rightmost
    // manually placed output, after any outputs already placed automatically.
    int x = INT_MIN;
    int y = 0;
    wlr_output_layout_output* placed = nullptr;
    wl_list_for_each(placed, &m_outputs.layout()->outputs, link) {
      int width = 0;
      int height = 0;
      wlr_output_effective_resolution(placed->output, &width, &height);
      if (placed->output != m_output.wlr() && !placed->auto_configured && placed->x + width > x) {
        x = placed->x + width;
        y = placed->y;
      }
    }
    if (x == INT_MIN) {
      x = 0;
    }
    wl_list_for_each(placed, &m_outputs.layout()->outputs, link) {
      if (placed->output != m_output.wlr() && placed->auto_configured) {
        int width = 0;
        int height = 0;
        wlr_output_effective_resolution(placed->output, &width, &height);
        x += width;
      }
    }
    return {x, y};
  }

  void OutputSettings::joinLayout() const {
    wlr_output_layout* layout = m_outputs.layout();
    const OutputRule* active = rule();
    if (active != nullptr && active->position) {
      wlr_output_layout_add(layout, m_output.wlr(), (*active->position)[0], (*active->position)[1]);
      return;
    }
    // wlroots places automatic heads in list order. Reinsert a disabled head before its original
    // right neighbour so a rollback preserves both the order and future automatic reflow (output/preview).
    if (rollback() != nullptr && m_preview->automaticX && !wlr_output_layout_get(layout, m_output.wlr())) {
      wlr_output_layout_output* next = nullptr;
      wl_list_for_each(next, &layout->outputs, link) {
        Output* neighbour = Output::from(DesktopOutput::from(next->output));
        const Preview* other = neighbour != nullptr ? neighbour->settings().m_preview.get() : nullptr;
        if (other != nullptr && other->automaticX > m_preview->automaticX) {
          auto* restored = wlr_output_layout_add(layout, m_output.wlr(), *m_preview->automaticX, next->y);
          wl_list_remove(&restored->link);
          wl_list_insert(next->link.prev, &restored->link);
          break;
        }
      }
    }
    wlr_output_layout_add_auto(layout, m_output.wlr());
  }

} // namespace umbriel
