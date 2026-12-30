#pragma once

#include "output/colorimetry.h"

#include <optional>
#include <string>

struct wlr_output;
struct wlr_renderer;

namespace umbriel {

  struct OutputRule;

  // What is known about one panel's colours, from its configured ICC file or its EDID, and the transforms built from
  // it. Resolved independently of sdr_gamut, so diagnostics can report what was measured.
  class PanelProfile {
  public:
    // Characterizes the panel from the configured source, falling back from an unusable ICC file to the EDID. An
    // unchanged source is kept unless `force`. Returns whether it resolved again, which changes the descriptions the
    // output advertises.
    bool update(wlr_output* output, const OutputRule* rule, const wlr_renderer& renderer, bool force);

    // "none" when nothing characterized the output, "edid", or the path of the ICC file that was applied.
    const std::string& source() const { return m_source; }
    // Null when uncharacterized. Callers that put it on the wire must gate on the rendering destination first (see
    // ColorManager::descriptionForOutput).
    const PanelColorimetry* colorimetry() const { return m_colorimetry ? &*m_colorimetry : nullptr; }
    // Raw ICC bytes behind get_information's icc_file advertising: the exact file bytes for file characterizations, a
    // synthesized matrix-shaper profile for EDID ones, and nothing when inert or built without lcms2.
    const IccProfileStore& iccStore() const { return m_iccStore; }
    // Content decode for a sampled panel curve, shared with the descriptions that advertise it and held by any scene
    // buffer tagged with one. Null when the curve is named or an exact power.
    const SharedColorTransform& decodeTransform() const { return m_decodeTransform; }
    // SDR gamut mapping into the panel's colours, null unless sdr_gamut is "srgb" and the panel is characterized.
    wlr_color_transform* transform() const { return m_transform.get(); }
    // Whether `transform` carries the profile's vcgt calibration.
    bool calibrated() const { return m_calibrated; }

  private:
    std::string m_key;
    bool m_resolved = false;
    std::string m_source = "none";
    std::optional<PanelColorimetry> m_colorimetry;
    IccProfileStore m_iccStore;
    SharedColorTransform m_decodeTransform;
    ColorTransformPtr m_transform;
    bool m_calibrated = false;
  };

} // namespace umbriel
