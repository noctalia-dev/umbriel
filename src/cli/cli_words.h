#pragma once

#include <string_view>

namespace umbriel::completion {

  // The words the completion engine offers. Nothing outside the engine reads them: the dispatch in `main.cpp` spells
  // the command line with its own literals.
  inline constexpr std::string_view kCliMsg = "msg";
  inline constexpr std::string_view kCliSubscribe = "subscribe";
  inline constexpr std::string_view kCliConfig = "config";
  inline constexpr std::string_view kCliCompletions = "completions";
  inline constexpr std::string_view kCliComplete = "complete";
  inline constexpr std::string_view kCliHelp = "help";
  inline constexpr std::string_view kCliConfigValidate = "validate";
  inline constexpr std::string_view kCliConfigSchema = "schema";
  inline constexpr std::string_view kCliJsonFlag = "--json";
  inline constexpr std::string_view kCliJsonShortFlag = "-j";
  inline constexpr std::string_view kCliSpawnFlag = "-s";
  inline constexpr std::string_view kCliConfigFlag = "-c";
  inline constexpr std::string_view kCliGreeterFlag = "--greeter";
  inline constexpr std::string_view kCliHelpShortFlag = "-h";
  inline constexpr std::string_view kCliHelpFlag = "--help";
  inline constexpr std::string_view kCliVersionFlag = "--version";
  inline constexpr std::string_view kCliVersionShortFlag = "-v";
  inline constexpr std::string_view kCliVersionUpperFlag = "-V";

} // namespace umbriel::completion
