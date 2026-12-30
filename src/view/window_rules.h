#pragma once

#include "config/config.h"
#include "config/resolve_rules.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  class CaptureSessions;
  class DesktopOutput;
  class SessionState;
  class View;

  // Which window rules apply to a window: the facts they match on, the resolution cached for those facts, and the
  // snapshot its opening settings came from.
  class WindowRules {
  public:
    // Latest settled opening rules, plus every earlier resolution considered. The history keeps an earlier one-shot
    // value from replaying when independent identity signals temporarily remove and then restore it.
    struct Opening {
      ResolvedWindowRule rules;
      std::vector<ResolvedWindowRule> history;
      WindowRuleState state;
      std::optional<std::string> appId;
      std::optional<std::string> title;
      std::optional<std::string> xdgTag;
      ContentType contentType = ContentType::None;
      // Opening identity can settle independently. The first title and first
      // non-none content type each get one chance to add one-shot rule effects.
      bool titleSettled = false;
      bool contentTypeSettled = false;
    };

    WindowRules(View& view, const SessionState& session, const CaptureSessions& captures);

    WindowRules(const WindowRules&) = delete;
    WindowRules& operator=(const WindowRules&) = delete;

    // Window rules, resolved at most once per (config, app-id, titles, XDG tag, content type, window state).
    // Resolution runs every rule's regexes, and it is reached on focus changes and on every identity change; a
    // terminal that retitles per command would otherwise pay the whole rule set on each one. Window state is part of
    // the key because `match.is_focused` and its siblings make it a matching criterion, not just a consumer of the
    // result.
    const ResolvedWindowRule& resolved();
    // The next resolved() resolves again, for facts outside its key such as the startup age.
    void invalidate() { m_generation = 0; }
    // The rules for `state` on `output`, or without one when it is null. Never cached.
    ResolvedWindowRule resolve(const WindowRuleState& state, const DesktopOutput* output) const;
    // Resolves the rules with `alone` forced, so the alone effect can compare both outcomes, and so the opening paths
    // can read the alone rules before the view is in the layout. `output` selects what `match.output` tests; null
    // resolves against the window's current output.
    ResolvedWindowRule resolveWithAlone(bool alone, const DesktopOutput* output = nullptr) const;
    // The live window state the `match.is_*` selectors test.
    WindowRuleState state() const;
    // The title the window mapped with, or the current one before it maps.
    std::optional<std::string_view> initialTitle() const;
    void noteInitialTitle();

    // The opening snapshot starts at map and ends at unmap.
    const Opening& opening() const { return m_opening; }
    void beginOpening(const ResolvedWindowRule& rule, const WindowRuleState& state);
    void endOpening() { m_opening = {}; }
    // The identity the client sends after map can each settle once.
    void settleTitle();
    void settleContentType();
    // The opening rules of the identity settled so far, in the state the window opened in.
    ResolvedWindowRule resolveOpening() const;
    void recordOpening(const ResolvedWindowRule& rule);

    // Effective optional window-rule override used by tearing diagnostics.
    std::optional<bool> tearingOverride() { return resolved().allowTearing; }
    bool confinePointer() { return resolved().confinePointer.value_or(false); }
    double touchpadScrollFactor() { return resolved().touchpadScrollFactor.value_or(1.0); }
    bool allowsShortcutsInhibit() { return resolved().allowShortcutsInhibit.value_or(true); }
    bool borderUnfocused();

  private:
    View& m_view;
    const SessionState& m_session;
    const CaptureSessions& m_captures;

    // The cached resolution and its key; generation 0 means never resolved.
    ResolvedWindowRule m_rules;
    uint64_t m_generation = 0;
    std::optional<std::string> m_appId;
    std::optional<std::string> m_title;
    std::optional<std::string> m_keyInitialTitle;
    std::optional<std::string> m_xdgTag;
    ContentType m_contentType = ContentType::None;
    WindowRuleState m_state;
    // `match.output` resolves against the window's output, so it is part of the resolution key too.
    const DesktopOutput* m_output = nullptr;

    Opening m_opening;
    std::optional<std::string> m_initialTitle;
  };

} // namespace umbriel
