#include "config/chord.h"

// <cmath> must precede the Wayland headers to avoid a libstdc++ 16 include-order failure.
// clang-format off
#include <cmath>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
// WLR_MODIFIER_* only. Pulling src/wlr.h would drag SceneFX and the renderer
// into a translation unit that parses strings.
extern "C" {
#include <wlr/types/wlr_keyboard.h>
}
// clang-format on

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace umbriel {

  namespace {

    std::string toLower(std::string_view text) {
      std::string lowered(text);
      std::ranges::transform(lowered, lowered.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
      });
      return lowered;
    }

    WheelDirection wheelFromName(std::string_view lowered) {
      if (lowered == "wheelup") {
        return WheelDirection::Up;
      }
      if (lowered == "wheeldown") {
        return WheelDirection::Down;
      }
      if (lowered == "wheelleft") {
        return WheelDirection::Left;
      }
      if (lowered == "wheelright") {
        return WheelDirection::Right;
      }
      return WheelDirection::None;
    }

    bool applyModifier(std::string_view token, Keybind& output) {
      const std::string modifier = toLower(token);
      if (modifier == "mod") {
        output.useMod = true;
      } else if (modifier == "shift") {
        output.modifiers |= WLR_MODIFIER_SHIFT;
      } else if (modifier == "ctrl" || modifier == "control") {
        output.modifiers |= WLR_MODIFIER_CTRL;
      } else if (modifier == "alt") {
        output.modifiers |= WLR_MODIFIER_ALT;
      } else if (modifier == "super" || modifier == "logo" || modifier == "win") {
        output.modifiers |= WLR_MODIFIER_LOGO;
      } else {
        return false;
      }
      return true;
    }

    // Fold every token but the last into the bind's modifier state.
    bool applyModifiers(const std::vector<std::string_view>& tokens, Keybind& output) {
      for (size_t index = 0; index + 1 < tokens.size(); ++index) {
        if (!applyModifier(tokens[index], output)) {
          return false;
        }
      }
      return true;
    }

    // Strip a leading "submap[name]" (with optional trailing comma) and record it.
    // Returns false when the prefix is present but malformed.
    bool takeSubmapPrefix(std::string_view& chord, Keybind& output) {
      constexpr std::string_view kPrefix = "submap[";
      if (!chord.starts_with(kPrefix)) {
        return true;
      }
      const size_t closeBracket = chord.find(']');
      if (closeBracket == std::string_view::npos) {
        return false;
      }
      output.submap = chord.substr(kPrefix.size(), closeBracket - kPrefix.size());
      if (output.submap.empty()) {
        return false;
      }
      size_t restStart = closeBracket + 1;
      if (restStart < chord.size() && chord[restStart] == ',') {
        ++restStart;
      }
      if (restStart >= chord.size()) {
        return false;
      }
      chord = chord.substr(restStart);
      return true;
    }

    bool splitChordTokens(std::string_view chord, std::vector<std::string_view>& tokens) {
      size_t start = 0;
      while (start <= chord.size()) {
        const size_t separator = chord.find('+', start);
        const size_t end = separator == std::string_view::npos ? chord.size() : separator;
        const std::string_view token = chord.substr(start, end - start);
        if (token.empty()) {
          return false;
        }
        tokens.push_back(token);
        if (separator == std::string_view::npos) {
          break;
        }
        start = separator + 1;
      }
      return !tokens.empty();
    }

  } // namespace

  uint32_t mouseButtonFromName(std::string_view name) {
    const std::string lowered = toLower(name);
    if (lowered == "mouseleft") {
      return BTN_LEFT;
    }
    if (lowered == "mouseright") {
      return BTN_RIGHT;
    }
    if (lowered == "mousemiddle") {
      return BTN_MIDDLE;
    }
    if (lowered == "mouseback") {
      return BTN_SIDE;
    }
    if (lowered == "mouseforward") {
      return BTN_EXTRA;
    }
    return 0;
  }

  const char* mouseButtonName(uint32_t button) {
    switch (button) {
    case BTN_LEFT:
      return "MouseLeft";
    case BTN_RIGHT:
      return "MouseRight";
    case BTN_MIDDLE:
      return "MouseMiddle";
    case BTN_SIDE:
      return "MouseBack";
    case BTN_EXTRA:
      return "MouseForward";
    default:
      return nullptr;
    }
  }

  uint32_t canonicalMouseButton(uint32_t button) {
    switch (button) {
    case BTN_BACK:
      return BTN_SIDE;
    case BTN_FORWARD:
      return BTN_EXTRA;
    default:
      return button;
    }
  }

  bool parseChord(std::string_view chord, Keybind& output) {
    output = Keybind{};

    if (!takeSubmapPrefix(chord, output)) {
      return false;
    }

    std::vector<std::string_view> tokens;
    if (!splitChordTokens(chord, tokens)) {
      return false;
    }
    if (tokens.size() == 1 && applyModifier(tokens.front(), output)) {
      output.modifierOnly = true;
      output.repeat = false;
      return true;
    }

    const std::string lastLower = toLower(tokens.back());
    const WheelDirection wheelDir = wheelFromName(lastLower);
    const uint32_t mouseButton = mouseButtonFromName(lastLower);

    if (wheelDir != WheelDirection::None || mouseButton != 0) {
      // A bare wheel or mouse-button bind would hijack all client input.
      if (tokens.size() < 2) {
        return false;
      }
      if (!applyModifiers(tokens, output)) {
        return false;
      }
      output.wheel = wheelDir;
      output.mouseButton = mouseButton;
      return true;
    }

    const std::string keyName(tokens.back());
    const xkb_keysym_t keysym = xkb_keysym_from_name(keyName.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
    if (keysym == XKB_KEY_NoSymbol) {
      return false;
    }

    if (!applyModifiers(tokens, output)) {
      return false;
    }

    output.keysym = xkb_keysym_to_lower(keysym);
    return true;
  }

} // namespace umbriel
