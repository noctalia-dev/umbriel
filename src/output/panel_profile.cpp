#include "output/panel_profile.h"

#include "config/outputs.h"
#include "core/log.h"
#include "output/hdr_metadata.h"
#include "wlr.h"

#include <cstdint>
#include <fcntl.h>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

extern "C" {
#include <umbrielfx/render/icc.h>
}

namespace umbriel {

  namespace {
    constexpr Logger kLog("output");

    // Content stamp mixed into the characterization key: an EDID change must
    // re-resolve even when the config text is unchanged.
    std::string edidFingerprint(const std::vector<uint8_t>& blob) {
      uint64_t hash = 1469598103934665603ULL;
      for (const uint8_t byte : blob) {
        hash = (hash ^ byte) * 1099511628211ULL;
      }
      return std::to_string(blob.size()) + ":" + std::to_string(hash);
    }
  } // namespace

  // Resolves the panel characterization (ICC file, EDID, or none) and builds
  // the SDR gamut transform from it; the description refresh fires on every
  // path that leaves the resolved state changed.
  bool PanelProfile::update(wlr_output* output, const OutputRule* rule, const wlr_renderer& renderer, bool force) {
    const std::string source = rule != nullptr ? rule->colorProfile : "none";
    const SdrGamut gamut = rule != nullptr ? rule->sdrGamut : SdrGamut::Native;
    // The key carries the profile file's mtime and the EDID fingerprint, so an
    // edited profile or a changed EDID re-reads on re-apply without waiting for
    // anything else to change.
    std::string key = source
        + "|"
        + std::to_string(rule != nullptr ? rule->colorProfileMtime : 0LL)
        + "|"
        + (gamut == SdrGamut::Srgb ? "srgb" : "native");
    if (source != "none") {
      key += "|" + edidFingerprint(edidBlobForOutput(output));
    }
    if (!force && m_resolved && m_key == key) {
      return false;
    }
    m_key = key;
    m_resolved = true;
    m_transform.reset();
    m_calibrated = false;
    m_decodeTransform.reset();
    m_colorimetry.reset();
    m_iccStore.reset();
    m_source = "none";

    if (source == "none") {
      return true;
    }

    // Characterization priority: ICC file > EDID > none. Failures fall back
    // down that chain instead of failing the config (never fail the output).
    std::optional<PanelColorimetry> panel;
    ColorTransformPtr calibration;
    const auto stageTransform = [this, output](ColorTransformPtr encode, wlr_color_transform* ramp) {
      if (ramp != nullptr) {
        wlr_color_transform* stages[] = {encode.get(), ramp};
        ColorTransformPtr calibrated(wlr_color_transform_init_pipeline(stages, std::size(stages)));
        if (calibrated) {
          m_calibrated = true;
          encode = std::move(calibrated);
        } else {
          kLog.warn("output '{}': failed to stage the vcgt calibration ramp", output->name);
        }
      }
      m_transform = std::move(encode);
    };
    if (source != "edid") {
      // The apply-time read is authoritative: the load-time check only rejects
      // obviously unusable paths, and the file can have changed or disappeared
      // since. O_NONBLOCK plus the regular-file check keeps a FIFO or device
      // path from blocking the compositor thread.
      constexpr size_t kMaxProfileBytes = 32 * 1024 * 1024;
      const std::string& profilePath = source;
      std::vector<uint8_t> bytes;
      const int fd = open(profilePath.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
      if (fd < 0) {
        kLog.warn("output '{}': cannot read color profile '{}'; falling back to EDID", output->name, profilePath);
      } else {
        struct stat metadata{};
        if (fstat(fd, &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
          kLog.warn(
              "output '{}': color profile '{}' must be a readable regular file; falling back to EDID", output->name,
              profilePath
          );
        } else if (metadata.st_size <= 0 || static_cast<std::uint64_t>(metadata.st_size) > kMaxProfileBytes) {
          kLog.warn("output '{}': cannot read color profile '{}'; falling back to EDID", output->name, profilePath);
        } else {
          bytes.resize(static_cast<size_t>(metadata.st_size));
          size_t filled = 0;
          while (filled < bytes.size()) {
            const ssize_t count = read(fd, bytes.data() + filled, bytes.size() - filled);
            if (count <= 0) {
              bytes.clear();
              break;
            }
            filled += static_cast<size_t>(count);
          }
          if (bytes.empty()) {
            kLog.warn("output '{}': cannot read color profile '{}'; falling back to EDID", output->name, profilePath);
          }
        }
        close(fd);
      }
      if (!bytes.empty()) {
        IccParse parsed = parseIccProfile(bytes);
        for (const std::string& warning : parsed.warnings) {
          kLog.warn("output '{}': color profile '{}': {}", output->name, profilePath, warning);
        }
        if (parsed.hasDisplayLuts) {
          if (gamut == SdrGamut::Srgb && renderer.features.output_color_transform) {
            ColorTransformPtr encode(wlr_color_transform_init_linear_to_icc(bytes.data(), bytes.size()));
            SharedColorTransform decode =
                shareColorTransform(fx_color_transform_init_icc_to_linear(bytes.data(), bytes.size()));
            if (encode && decode) {
              stageTransform(std::move(encode), parsed.calibration.get());
              m_decodeTransform = std::move(decode);
              m_source = profilePath;
              m_iccStore = iccStoreForFileProfile(bytes);
              kLog.info("output '{}': SDR gamut mapping active ({} through a 3D ICC LUT)", output->name, source);
              return true;
            }
            parsed.error = "failed to build output ICC transforms";
          } else {
            parsed.error = "3D ICC LUTs need sdr_gamut = \"srgb\" and an FP16 output renderer";
          }
        }
        if (parsed.colorimetry) {
          panel = std::move(parsed.colorimetry);
          calibration = std::move(parsed.calibration);
          m_source = profilePath;
          // The advertised profile is the file exactly as configured.
          m_iccStore = iccStoreForFileProfile(bytes);
        } else {
          kLog.warn(
              "output '{}': color profile '{}' rejected ({}); falling back to EDID", output->name, profilePath,
              parsed.error
          );
        }
      }
    }
    if (!panel) {
      panel = panelColorimetryFromEdid(edidBlobForOutput(output), output->default_primaries);
      if (!panel) {
        kLog.warn(
            "output '{}': no usable color characterization ({}); SDR gamut mapping stays inactive", output->name,
            source == "edid" ? "no EDID" : "no EDID fallback"
        );
        return true;
      }
      // EDID characterization: the advertised profile is synthesized from the
      // panel colorimetry (nothing when built without lcms2).
      m_source = "edid";
      m_iccStore = iccStoreForPanel(&*panel);
    }
    m_colorimetry = std::move(panel);

    // "native" stages no SDR output transform at all: pixels stay bit-identical
    // to an uncharacterized output even with a profile configured. The protocol
    // descriptions follow the same rule: they name the sRGB destination the
    // renderer writes, so a client that tags with them renders identically too
    // (see ColorManager::descriptionForOutput).
    if (gamut == SdrGamut::Native) {
      return true;
    }
    if (!renderer.features.output_color_transform) {
      kLog.warn("output '{}': SDR gamut mapping needs the renderer's FP16 output transform", output->name);
      return true;
    }

    ColorTransformPtr transform(buildSdrGamutTransform(*m_colorimetry));
    if (transform == nullptr) {
      kLog.error("output '{}': failed to build the SDR gamut transform", output->name);
      return true;
    }
    // A sampled curve has no named or power form on the content path, so the
    // advertised description carries a decode table. Refuse to stage the
    // mapping without it: content tagged with the advertised description would
    // otherwise decode through the wrong curve.
    if (m_colorimetry->transfer.kind == PanelTransfer::Kind::Curve && m_colorimetry->transfer.exponent <= 0.0F) {
      m_decodeTransform = shareColorTransform(buildPanelDecodeTransform(*m_colorimetry));
      if (m_decodeTransform == nullptr) {
        kLog.error("output '{}': failed to build the SDR panel decode table", output->name);
        return true;
      }
    }
    stageTransform(std::move(transform), calibration.get());
    kLog.info("output '{}': SDR gamut mapping active ({} into panel colorimetry)", output->name, source);
    return true;
  }

} // namespace umbriel
