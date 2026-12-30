#pragma once

#include "config/resolve_rules.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

struct wl_event_loop;
struct wl_event_source;
struct wlr_box;

namespace umbriel {

  class DesktopOutput;
  class DesktopOutputs;
  class ScratchpadManager;
  class SessionState;
  class View;
  class Workspace;
  class WorkspaceInventory;
  struct OpeningDestinations;
  enum class LayoutAttachOrigin;
  struct WorkspaceLaunchAnchor;

  // Where a window opens: the place its launcher reserved for it, the output and workspace its rules pick, and what it
  // asked for before it mapped.
  class OpeningPlacement {
  public:
    OpeningPlacement(
        View& view, const OpeningDestinations& destinations, const SessionState& session, wl_event_loop* loop
    );
    ~OpeningPlacement();

    OpeningPlacement(const OpeningPlacement&) = delete;
    OpeningPlacement& operator=(const OpeningPlacement&) = delete;

    // Reserves `workspace` for this window until it maps or the timeout passes. `token` names the launch.
    bool assign(
        std::string_view token, std::shared_ptr<WorkspaceLaunchAnchor> workspace, uint32_t timeoutMsec,
        std::string_view scratchpad, bool floating
    );
    bool consumeActivation(std::string_view token);
    bool cancel(std::string_view token);
    // Ends the reservation. `reconcile` lets the reserved workspace go when nothing else keeps it.
    void clear(bool reconcile, bool clearToken);
    // A same-app window remembers the workspace under the pad without keeping an empty workspace alive.
    void inheritScratchpad(const Workspace& workspace, std::string_view scratchpad);
    bool pending() const { return m_pending.has_value(); }
    bool fromFocusedApp() const { return m_pending == Origin::FocusedApp; }
    // The launch workspace while it still exists.
    Workspace* launchWorkspace() const;
    const std::string& scratchpad() const { return m_scratchpad; }
    bool floating() const { return m_floating; }
    // True when the rules name a place of their own, which wins over the launcher's.
    bool overriddenBy(const ResolvedWindowRule& rule) const;
    // The scratchpad the window opens in, by its rules or its launcher. Empty for none.
    std::string_view scratchpadFor(const ResolvedWindowRule& rule) const;
    // The activation token found in the client's environment, claimed at the opening configure.
    void setInheritedToken(std::string token) { m_inheritedToken = std::move(token); }
    std::string takeInheritedToken() { return std::exchange(m_inheritedToken, {}); }

    // Activation can arrive after the XDG role exists but before its first buffer. Preserve its provenance until map,
    // when the window's final metadata is available for rule matching.
    void deferActivation(bool trusted);
    std::optional<bool> takeDeferredActivation() { return std::exchange(m_deferredActivation, std::nullopt); }
    void recordParentRequest(bool parentRequested);
    // The window opened as a child of another, even when wlroots dropped the parent because it is not mapped.
    bool parented() const;
    // The window's own shape asks for a tile.
    bool looksTiled() const;
    void windowUnmapped();

    // Gives a mapped window that never had a workspace one, by its rules. False when no workspace can take it.
    bool attachOrphan();
    bool attach(const ResolvedWindowRule& rule, LayoutAttachOrigin origin);
    // Opening rules resolved against the output the window is about to open on. Placement rules pick that output
    // and `match.output` rules pick the placement, so resolution iterates until the prediction settles.
    ResolvedWindowRule resolveRules(const WindowRuleState& state) const;
    // The output the placement rules in `rule` would open this window on, mirroring the map-time attach order.
    DesktopOutput* predictedOutput(const ResolvedWindowRule& rule) const;
    DesktopOutput* preferredOutput(const ResolvedWindowRule& rule) const;
    // The usable area an opening window is sized against: the target output's,
    // then its full layout box, then whatever sits under the cursor. A hotplug
    // race can leave an output with no usable area computed yet.
    wlr_box usableArea(DesktopOutput* targetOutput) const;

  private:
    static int onTimeout(void* data);

    View& m_view;
    const DesktopOutputs& m_outputs;
    const SessionState& m_session;
    WorkspaceInventory& m_workspaces;
    ScratchpadManager& m_scratchpads;
    wl_event_loop* m_loop;

    enum class Origin : std::uint8_t { Token, FocusedApp };
    std::optional<Origin> m_pending;
    std::weak_ptr<WorkspaceLaunchAnchor> m_anchor;
    std::shared_ptr<WorkspaceLaunchAnchor> m_reservation;
    std::string m_scratchpad;
    bool m_floating = false;
    std::optional<std::string> m_token;
    std::string m_inheritedToken;
    wl_event_source* m_timer = nullptr;
    // The raw pre-map set_parent request. wlroots discards an unmapped target,
    // but its presence still determines the window's opening layout policy.
    bool m_parentRequested = false;
    // nullopt means no pre-map request, false means untrusted, true means trusted. A trusted request wins if both
    // arrive before map. Window-rule policy is deliberately resolved only after the window maps.
    std::optional<bool> m_deferredActivation;
  };

} // namespace umbriel
