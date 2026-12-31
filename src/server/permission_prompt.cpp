#include "server/permission_prompt.h"

#include <format>

namespace umbriel {

  std::string printableApplication(std::string_view name) {
    std::string printable;
    printable.reserve(name.size());
    for (const unsigned char character : name) {
      printable += character >= 32 && character < 127 ? static_cast<char>(character) : '?';
    }
    return printable;
  }

  QuitConfirm::Question question(const SessionQuitPrompt& /*prompt*/) {
    return {
        .heading = "Quit Umbriel?", .detail = "Enter confirms; any other key or click cancels", .destructive = true
    };
  }

  QuitConfirm::Question question(const ScreenCastPrompt& /*prompt*/) {
    return {
        .heading = "Allow screencast target changes?",
        .detail = "This can reveal another window or screen. Enter confirms; any other key or click cancels"
    };
  }

#if UMBRIEL_HAS_XWAYLAND
  QuitConfirm::Question question(const InputEmulationPrompt& prompt) {
    return {
        .heading = "Allow desktop control?",
        .detail = std::format(
            "An X11 application claiming to be '{}' wants to control your pointer and keyboard.\n"
            "Enter allows it for this Umbriel session; Escape denies it.",
            printableApplication(prompt.application)
        )
    };
  }
#endif

  QuitConfirm::Question question(const InputCapturePrompt& prompt) {
    std::string_view choices = "Enter allows this capture session.\n"
                               "Any other key or click denies it.";
    if (prompt.persistMode == 1) {
      choices = "Enter allows once.\n"
                "R remembers approval while the application runs.\n"
                "Any other key or click denies it.";
    } else if (prompt.persistMode == 2) {
      choices = "Enter allows once.\n"
                "R remembers approval until you revoke it.\n"
                "Any other key or click denies it.";
    }
    return {
        .heading = "Allow input capture?",
        .detail = std::format(
            "\nA client requesting capture for '{}' wants to send your input to another application.\n"
            "The application label is supplied by the requester.\n\n"
            "{}\n\n"
            "Press Ctrl+Alt+Escape to stop capture and restore local control.",
            prompt.application.empty() ? "Unknown application" : printableApplication(prompt.application), choices
        )
    };
  }

} // namespace umbriel
