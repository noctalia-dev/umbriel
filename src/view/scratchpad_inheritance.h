#pragma once

#include "config/config.h"

#include <string_view>
#include <sys/types.h>

namespace umbriel {

  // This is a placement heuristic for independent X11 windows. Never infer a transient or grant activation from it.
  inline bool allowsScratchpadInheritance(const ResolvedWindowRule& rule) {
    return rule.inheritScratchpad.value_or(false)
        && !rule.defaultOutput
        && !rule.defaultWorkspace
        && !rule.defaultScratchpad
        && !rule.defaultPinned.value_or(false);
  }

  inline bool sameXwaylandApplication(pid_t pid, const char* appId, pid_t otherPid, const char* otherAppId) {
    return pid > 0
        && pid == otherPid
        && appId != nullptr
        && *appId != '\0'
        && otherAppId != nullptr
        && std::string_view(appId) == otherAppId;
  }

} // namespace umbriel
