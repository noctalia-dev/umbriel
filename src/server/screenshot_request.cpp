#include "server/screenshot_request.h"

#include "config/action_parse.h"
#include "config/config.h"
#include "config/screenshot_options.h"

namespace umbriel {
  namespace {
    ScreenshotDestination destination(const ScreenshotArg& arg, const ScreenshotConfig& settings) {
      if (!arg.pipe.empty()) {
        return ScreenshotToCommand{arg.pipe};
      }
      ScreenshotToUser user{
          .copy = arg.enabled(ScreenshotOption::CopyToClipboard, settings.copyToClipboard),
          .path = std::nullopt,
      };
      if (!arg.enabled(ScreenshotOption::SaveToFile, settings.saveToFile)) {
        return user;
      }
      if (const auto* directory = arg.value(ScreenshotOption::Directory)) {
        // Only the configured file name is a strftime pattern.
        std::string path;
        for (const char character : *directory) {
          path.append(character == '%' ? 2 : 1, character);
        }
        user.path = path + "/" + settings.path.substr(settings.path.rfind('/') + 1);
      } else {
        user.path = settings.path;
      }
      return user;
    }
  } // namespace

  ScreenshotTarget screenshotTarget(KeybindAction action, bool pick) {
    if (pick) {
      return ScreenshotTarget::PickOutput;
    }
    switch (action) {
    case KeybindAction::ScreenshotOutput:
      return ScreenshotTarget::Output;
    case KeybindAction::ScreenshotWindow:
      return ScreenshotTarget::Window;
    case KeybindAction::ScreenshotRegion:
      return ScreenshotTarget::Region;
    default:
      return ScreenshotTarget::Desktop;
    }
  }

  ScreenshotRequest
  screenshotRequest(ScreenshotTarget target, const ScreenshotArg& arg, const ScreenshotConfig& settings) {
    return {
        .target = target,
        .output = arg.output,
        .freeze = arg.enabled(ScreenshotOption::FreezeScreen, settings.freezeScreen),
        .confirm = arg.enabled(ScreenshotOption::ConfirmRegion, settings.confirmRegion),
        .region =
            {.modifier = settings.regionModifier,
             .style =
                 {.borderWidth = settings.regionBorderWidth,
                  .dimOpacity = settings.regionDimOpacity,
                  .showHint = settings.showRegionHint,
                  .showDimensions = settings.showRegionDimensions}},
        .destination = destination(arg, settings),
    };
  }
} // namespace umbriel
