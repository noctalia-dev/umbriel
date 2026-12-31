#pragma once

#include "config/config_diag.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class Section;

  enum class EffectKind : std::uint8_t { Animation, Border, Window, Backdrop, Screen, Cursor };
  enum class EffectSelectionPolicy : std::uint8_t { UnusedFirst, RoundRobin, Random };
  enum class EffectReferenceConstraint : std::uint8_t { PresetOnly, PresetOrPool, PoolRequired };

  std::optional<EffectSelectionPolicy> parseEffectSelectionPolicy(std::string_view text);
  std::string_view effectSelectionPolicyName(EffectSelectionPolicy policy);

  // Stable inner-to-outer composition order for effects sharing a target. Values equal the FX_SLOT_* indices.
  enum class AnimationEvent : unsigned {
    Window,
    Overlay,
    BorderEffect,
    Border,
    DimUnfocused,
    WindowsMove,
    WindowsResize,
    Drag,
    WindowsIn,
    WindowsOut,
    Scratchpad,
    Layers,
    Workspaces,
    Overview
  };

  std::optional<EffectKind> parseEffectKind(std::string_view text);
  std::string_view effectKindName(EffectKind kind);

  // Keep source text in the resolved configuration. File edits then participate
  // in config equality, and render paths never perform filesystem I/O.
  struct ShaderSource {
    std::string code;
    std::filesystem::path file = {};
    bool operator==(const ShaderSource&) const = default;
  };

  struct [[nodiscard]] ShaderReadResult {
    std::optional<ShaderSource> source;
    // Includes missing files so creating one can trigger another config load.
    std::vector<std::filesystem::path> watchPaths;
  };

  inline constexpr std::size_t kShaderSourceLimit = 256 * 1024;
  inline constexpr std::size_t kMaxMaterialPasses = 8;

  // Reads the shader file path under `key`. Relative file paths belong to the
  // TOML value's source file, including when tables were merged.
  ShaderReadResult readShaderSource(Section& section, std::string_view key, std::vector<ConfigDiagnostic>& diagnostics);

  // The reserved selector value that disables a default per window or output.
  inline constexpr std::string_view kEffectOff = "off";

  struct BorderLight {
    int spread = 80;        // 1-256 logical px
    float intensity = 1.0F; // 0-4
    float threshold = 0.5F; // 0-1
    bool operator==(const BorderLight&) const = default;
  };

  struct GlassLens {
    int refraction = 24;
    int bezel = 24;
    double dispersion = 0.1;
    double highlight = 0.5;
    double outline = 0.5;
    std::array<float, 4> tint{1.0F, 1.0F, 1.0F, 15.0F / 255.0F};
    bool operator==(const GlassLens&) const = default;
  };

  struct BackdropInput {
    int blurRadius = 0; // native radius in logical pixels; zero disables the extra input
    int blurPasses = 3;
    int padding = 0;              // maximum refraction displacement in logical pixels
    bool includeTitleBar = false; // shade client and translucent SSD as one frame
    bool operator==(const BackdropInput&) const = default;
  };

  struct EffectPreset {
    std::string name;
    EffectKind kind = EffectKind::Animation;
    // Empty code means the file was missing or unreadable: the preset exists so
    // references resolve, but it renders plainly.
    ShaderSource shader = {};
    // Additional ordered material passes; shader remains the first pass.
    std::vector<ShaderSource> passes = {}; // NOLINT(readability-redundant-member-init) supports designated initializers
    BackdropInput backdropInput = {};
    std::optional<GlassLens> glass = std::nullopt;
    bool palette = false;
    int padding = 0;          // border: 0-1024 logical px
    float speed = 1.0F;       // border: 0-10
    bool animated = true;     // border
    std::string overlay = {}; // NOLINT(readability-redundant-member-init) border: names a window preset
    std::optional<BorderLight> light = std::nullopt; // border
    int radius = 0;                                  // cursor: 0-4096, 0 = whole output
    bool inert() const {
      if (shader.code.empty()) {
        return true;
      }
      return std::ranges::any_of(passes, [](const auto& pass) { return pass.code.empty(); });
    }
    bool operator==(const EffectPreset&) const = default;
  };

  struct EffectPool {
    std::string name;
    EffectKind kind = EffectKind::Border;
    std::vector<std::string> members;
    EffectSelectionPolicy selection = EffectSelectionPolicy::UnusedFirst;
    bool operator==(const EffectPool&) const = default;
  };

  struct Effects {
    std::vector<EffectPreset> presets;
    std::vector<EffectPool> pools;
    std::string border; // "" = off
    std::string window;
    std::string backdrop;
    std::string screen;
    // Replaces `screen` on an output while a client captures it whole. "" = none.
    std::string screenCast;
    std::string cursor;
    int maxFps = 0; // 0-240, 0 follows the refresh rate
    bool inCapture = false;
    bool borderUnfocused = false;
    bool operator==(const Effects&) const = default;
  };

  const EffectPreset* findEffectPreset(const Effects& effects, std::string_view name);
  const EffectPool* findEffectPool(const Effects& effects, std::string_view name);
  // Empty and, when allowOff, "off" are valid; other references must satisfy kind and constraint.
  // Returns the diagnostic text on failure.
  std::optional<std::string> effectReferenceError(
      const Effects& effects, std::string_view name, EffectKind kind, bool allowOff,
      EffectReferenceConstraint constraint = EffectReferenceConstraint::PresetOnly
  );

} // namespace umbriel
