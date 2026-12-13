#pragma once

#include "config/config.h"

#include <string_view>
#include <sys/types.h>

namespace umbriel {

  // This is a placement heuristic for independent windows. Never infer a transient or grant activation from it.
  inline bool allowsScratchpadInheritance(const ResolvedWindowRule& rule) {
    return rule.inheritScratchpad.value_or(false)
        && !rule.defaultOutput
        && !rule.defaultWorkspace
        && !rule.defaultScratchpad
        && !rule.defaultPinned.value_or(false);
  }

  struct ScratchpadApplication {
    pid_t pid;
    const char* appId;
    bool xwayland;
  };

  inline bool sameScratchpadApplication(ScratchpadApplication a, ScratchpadApplication b) {
    return a.xwayland == b.xwayland
        && a.pid > 0
        && a.pid == b.pid
        && a.appId != nullptr
        && *a.appId != '\0'
        && b.appId != nullptr
        && std::string_view(a.appId) == b.appId;
  }

} // namespace umbriel
