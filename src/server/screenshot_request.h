#pragma once

#include "config/config.h"
#include "scene/screenshot_selection.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace umbriel {
  enum class KeybindAction;
  struct ScreenshotArg;
  class View;

  // What to capture. The values are the kinds of umbriel_screen_capture_manager_v1.
  enum class ScreenshotTarget : uint32_t { Output, Desktop, Window, Region, PickOutput, Outputs, PickColor };
  inline constexpr size_t kScreenshotTargetCount = 7;

  // Nobody waits for the image any more.
  struct ScreenshotDiscarded {};
  // The Wayland client that asked for it, as raw pixels.
  struct ScreenshotToClient {};
  // The standard input of a command.
  struct ScreenshotToCommand {
    std::string command;
  };
  struct ScreenshotToUser {
    bool copy = false;
    // A strftime pattern, absent when the image is not saved.
    std::optional<std::string> path;
  };
  // Where the image goes.
  using ScreenshotDestination =
      std::variant<ScreenshotDiscarded, ScreenshotToClient, ScreenshotToCommand, ScreenshotToUser>;

  // One screenshot, whether an action or a client asked for it.
  struct ScreenshotRequest {
    ScreenshotTarget target = ScreenshotTarget::Desktop;
    // For ScreenshotTarget::Output; empty for the preferred one.
    std::string output;
    // For ScreenshotTarget::Window; null for the focused one.
    View* window = nullptr;
    // Freeze the desktop during an interactive choice.
    bool freeze = true;
    // For ScreenshotTarget::Region.
    bool confirm = true;
    RegionOptions region;
    wlr_box area{};
    ScreenshotDestination destination;

    bool interactive() const {
      return target == ScreenshotTarget::Region
          || target == ScreenshotTarget::PickOutput
          || target == ScreenshotTarget::PickColor;
    }
  };

  // The target of a screenshot action. `pick` asks for the output to be chosen.
  ScreenshotTarget screenshotTarget(KeybindAction action, bool pick);
  // An action the compositor carries out itself, with the options given over the configured ones.
  ScreenshotRequest
  screenshotRequest(ScreenshotTarget target, const ScreenshotArg& arg, const ScreenshotConfig& settings);
} // namespace umbriel
