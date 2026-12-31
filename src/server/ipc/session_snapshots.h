#pragma once

#include <nlohmann/json_fwd.hpp>

namespace umbriel {

  class Bindings;
  class DwellClicker;
  class Keyboards;
  class LockController;
  class Overview;
  struct Config;
  struct ScreenCastCommand;

  // Session state outside the desktop listings, as commands reply and events carry it.

  nlohmann::json themeSnapshot(const Config& config);
  nlohmann::json overviewSnapshot(const Overview* overview);
  // Null without a physical keyboard.
  nlohmann::json keyboardLayoutSnapshot(const Keyboards& keyboards);
  nlohmann::json dwellClickSnapshot(const DwellClicker& clicker);
  // Null outside every submap.
  nlohmann::json submapSnapshot(const Bindings& bindings);
  nlohmann::json lockSnapshot(const LockController& lock);
  nlohmann::json screenCastSnapshot(const ScreenCastCommand& command);
  // Every action that binds and `msg` accept, in cheatsheet order.
  nlohmann::json actionsSnapshot();

} // namespace umbriel
