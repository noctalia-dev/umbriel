#include "view/window_rules.h"

#include "config/store.h"
#include "core/output_identity.h"
#include "core/session_state.h"
#include "scene/desktop_output.h"
#include "view/capture_sessions.h"
#include "view/view.h"
#include "view/view_services.h"
#include "workspace/workspace.h"

#include <algorithm>

namespace umbriel {

  WindowRules::WindowRules(View& view, const ViewServices& services)
      : m_view(view), m_session(services.session.state), m_captures(services.captures) {}

  std::optional<std::string_view> WindowRules::initialTitle() const {
    return m_view.mapped() ? m_initialTitle : ruleText(m_view.role().title());
  }

  void WindowRules::noteInitialTitle() { m_initialTitle = ruleText(m_view.role().title()); }

  bool WindowRules::borderUnfocused() { return resolved().borderUnfocused.value_or(config().effects.borderUnfocused); }

  ResolvedWindowRule WindowRules::resolve(const WindowRuleState& state, const DesktopOutput* output) const {
    std::optional<OutputIdentity> identity;
    if (output != nullptr) {
      identity = output->identity();
    }
    return resolveWindowRules(
        config(),
        {.appId = ruleText(m_view.role().appId()),
         .title = ruleText(m_view.role().title()),
         .xdgTag = m_view.xdgTag(),
         .contentType = m_view.content().type(),
         .state = state,
         .output = identity ? &*identity : nullptr,
         .initialTitle = initialTitle(),
         .sandboxEngine = m_view.role().sandboxEngine()},
        m_session.uptimeMs()
    );
  }

  ResolvedWindowRule WindowRules::resolveWithAlone(bool alone, const DesktopOutput* output) const {
    WindowRuleState forced = state();
    forced.alone = alone;
    return resolve(forced, output != nullptr ? output : m_view.currentOutput());
  }

  WindowRuleState WindowRules::state() const {
    const Workspace* workspace = m_view.workspace();
    const Workspace* own = m_view.attachment().attached() ? nullptr : workspace;
    return {
        .focused = m_view.focusChrome().focused(),
        .floating = !m_view.placement().tiled(),
        .fullscreen = m_view.role().scheduledFullscreen(),
        .maximized = m_view.role().scheduledMaximized(),
        .maximizedToEdges = m_view.maximize().toEdges(),
        .pinned = m_view.placement().ownPinned(),
        .scratchpad = m_view.inScratchpad(),
        .alone = m_view.alone().inLayout(),
        .onlyWindow = m_view.alone().onlyWindow(),
        .dialog = m_view.attachment().shellParent() != nullptr,
        .castTarget = m_captures.captures(m_view),
        .layout = own != nullptr ? std::optional{own->layoutMode()} : std::nullopt,
        .workspaceName = workspace != nullptr && !workspace->scratchpad() && workspace->named()
            ? std::optional{workspace->name()}
            : std::nullopt,
        .workspaceIndex = workspace != nullptr && !workspace->scratchpad() && workspace->attached()
            ? std::optional{workspace->index() + 1}
            : std::nullopt,
    };
  }

  const ResolvedWindowRule& WindowRules::resolved() {
    const std::optional<std::string_view> appId = ruleText(m_view.role().appId());
    const std::optional<std::string_view> title = ruleText(m_view.role().title());
    const std::optional<std::string_view> firstTitle = initialTitle();
    const uint64_t generation = configStore().generation();
    const DesktopOutput* output = m_view.currentOutput();
    const WindowRuleState current = state();

    // An unset identity string is a distinct key from an empty one: only the latter matches a pattern accepting the
    // empty string, so a client that replaces a missing title with an empty one must re-resolve.
    if (m_generation == generation
        && m_state == current
        && m_output == output
        && m_appId == appId
        && m_title == title
        && m_keyInitialTitle == firstTitle
        && m_xdgTag == m_view.xdgTag()
        && m_contentType == m_view.content().type()) {
      return m_rules;
    }

    m_rules = resolve(current, output);
    m_generation = generation;
    m_state = current;
    m_output = output;
    m_appId = appId;
    m_title = title;
    m_keyInitialTitle = firstTitle;
    m_xdgTag = m_view.xdgTag();
    m_contentType = m_view.content().type();
    return m_rules;
  }

  void WindowRules::beginOpening(const ResolvedWindowRule& rule, const WindowRuleState& state) {
    m_opening = Opening{
        .rules = rule,
        .history = {rule},
        .state = state,
        .appId = std::optional<std::string>(ruleText(m_view.role().appId())),
        .title = std::optional<std::string>(ruleText(m_view.role().title())),
        .xdgTag = m_view.xdgTag(),
        .contentType = m_view.content().type(),
        // Unsettled when any rule uses a title pattern: the first title the client sets after map re-applies
        // disruptive effects with the real title, even if the client mapped with a placeholder.
        .titleSettled = !anyWindowRuleHasTitlePattern(config()),
        .contentTypeSettled = m_view.content().type() != ContentType::None
            || std::ranges::none_of(config().windowRules, [](const WindowRule& candidate) {
                                return candidate.matchContentType.has_value();
                              }),
    };
  }

  void WindowRules::settleTitle() {
    m_opening.titleSettled = true;
    m_opening.appId = ruleText(m_view.role().appId());
    m_opening.title = ruleText(m_view.role().title());
  }

  void WindowRules::settleContentType() {
    m_opening.contentTypeSettled = true;
    m_opening.contentType = m_view.content().type();
  }

  ResolvedWindowRule WindowRules::resolveOpening() const {
    std::optional<OutputIdentity> identity;
    if (const DesktopOutput* output = m_view.currentOutput()) {
      identity = output->identity();
    }
    return resolveWindowRules(
        config(),
        {.appId = m_opening.appId,
         .title = m_opening.title,
         .xdgTag = m_opening.xdgTag,
         .contentType = m_opening.contentType,
         .state = m_opening.state,
         .output = identity ? &*identity : nullptr,
         .initialTitle = initialTitle(),
         .sandboxEngine = m_view.role().sandboxEngine()},
        m_session.uptimeMs()
    );
  }

  void WindowRules::recordOpening(const ResolvedWindowRule& rule) {
    m_opening.rules = rule;
    m_opening.history.push_back(rule);
  }

} // namespace umbriel
