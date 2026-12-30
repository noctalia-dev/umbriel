#pragma once

#include "config/rules.h"

#include <array>
#include <optional>
#include <string>
#include <utility>

namespace umbriel {

  class DesktopOutputs;
  class FocusManager;
  class Overview;
  class ScratchpadManager;
  class SessionState;
  class View;
  class WorkspaceInventory;
  struct ViewPointerHooks;
  struct ViewServices;

  // The settings a window opens with: applied once when it maps, and again for what a first title or content type
  // selects afterwards. A value that was applied never replays over what the user did since.
  class OpeningRules {
  public:
    OpeningRules(View& view, const ViewServices& services);

    OpeningRules(const OpeningRules&) = delete;
    OpeningRules& operator=(const OpeningRules&) = delete;

    struct Admission {
      // A pointer drag carries the window, so the drop places it.
      bool dragged = false;
      bool restoreTiled = false;
      bool warpPointer = false;
    };
    // Places, sizes and focuses a window that just mapped. `configuredSize` is the rule size its opening configure
    // carried.
    Admission admit(bool utility, const std::array<int, 2>& configuredSize);
    void applySettled();
    void applyColumnExtent(const ResolvedWindowRule& rule);
    // Puts the window in the scratchpad its parent is in, unless its rules placed it.
    [[nodiscard]] bool inheritScratchpad(bool restoreTiled);
    void windowUnmapped();

    // The named scrolling column this window opens in.
    void setColumn(std::optional<std::string> name, std::optional<int> order) {
      m_columnName = std::move(name);
      m_columnOrder = order;
    }
    const std::optional<std::string>& columnName() const { return m_columnName; }
    std::optional<int> columnOrder() const { return m_columnOrder; }
    // True when this window's extent rule sized its named scrolling column.
    bool ownsColumnExtent() const { return m_ownsColumnExtent; }
    void setOwnsColumnExtent(bool owns) { m_ownsColumnExtent = owns; }
    // The display the column this window opens in takes, from its opening rules.
    std::optional<ColumnDisplay> columnDisplay() const { return m_columnDisplay; }

  private:
    struct Pass {
      ResolvedWindowRule rule;
      bool utility = false;
      bool dragged = false;
      bool restoreTiled = false;
      bool launchRuleOverride = false;
      bool inScratchpad = false;
      bool inLaunchScratchpad = false;
      bool focus = false;
      bool warpPointer = false;
    };

    void admitToWorkspace(const ResolvedWindowRule& rule, bool launchRuleOverride);
    void admitToScratchpad(Pass& pass);
    std::optional<std::array<int, 2>> sizeFloat(const ResolvedWindowRule& rule, const std::array<int, 2>& configured);
    // Ends the launcher's reservation. True when the launch landed somewhere the user is not looking.
    bool settleLaunch(const Pass& pass);
    void focusOpening(Pass& pass, bool launchSilent);
    void applyStates(const Pass& pass);

    View& m_view;
    const DesktopOutputs& m_outputs;
    const SessionState& m_session;
    WorkspaceInventory& m_workspaces;
    ScratchpadManager& m_scratchpads;
    const Overview& m_overview;
    FocusManager& m_focus;
    const ViewPointerHooks& m_pointer;

    std::optional<std::string> m_columnName;
    std::optional<int> m_columnOrder;
    // True for the member that created its current named scrolling column.
    // Its own late width rule still applies after peers have joined.
    bool m_ownsColumnExtent = false;
    std::optional<ColumnDisplay> m_columnDisplay;
  };

} // namespace umbriel
