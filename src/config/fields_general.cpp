// [colors], [appearance], [overview], [hot_corners], [hot_edges], [general], [environment], [events], [workspaces],
// and [screencast].

#include "config/fields.h"
#include "config/keybind_parse.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {

    constexpr std::array<std::string_view, 12> kReservedEnvironmentNames{
        "WAYLAND_DISPLAY",     "WAYLAND_SOCKET",         "DISPLAY",
        "UMBRIEL_SOCKET",      "LIBEI_SOCKET",           "XDG_CURRENT_DESKTOP",
        "XDG_SESSION_DESKTOP", "XDG_SESSION_TYPE",       "UMBRIEL_DINIT_READY_FD",
        "UMBRIEL_DESKTOP_ID",  "UMBRIEL_DESKTOP_CONFIG", "UMBRIEL_DEFAULT_CONFIG",
    };

    const registry::Choices<TitleAlign>& titleAligns() {
      static const registry::Choices<TitleAlign> choices{
          {.name = "left", .value = TitleAlign::Left},
          {.name = "center", .value = TitleAlign::Center},
          {.name = "right", .value = TitleAlign::Right},
      };
      return choices;
    }

    const registry::Fields<Config::Colors>& colorFields() {
      using registry::color;
      using C = Config::Colors;
      static const registry::Fields<C::TitleBar> titleBar{
          color("background", &C::TitleBar::background),
          color("background_unfocused", &C::TitleBar::backgroundUnfocused),
          color("text", &C::TitleBar::text),
          color("text_unfocused", &C::TitleBar::textUnfocused),
          color("close", &C::TitleBar::close),
          color("close_glyph", &C::TitleBar::closeGlyph),
          color("close_glyph_hover", &C::TitleBar::closeGlyphHover),
          color("maximize", &C::TitleBar::maximize),
          color("maximize_glyph", &C::TitleBar::maximizeGlyph),
          color("maximize_glyph_hover", &C::TitleBar::maximizeGlyphHover),
          color("minimize", &C::TitleBar::minimize),
          color("minimize_glyph", &C::TitleBar::minimizeGlyph),
          color("minimize_glyph_hover", &C::TitleBar::minimizeGlyphHover),
      };
      static const registry::Fields<C::Border> border{
          color("focused", &C::Border::focused),
          color("unfocused", &C::Border::unfocused),
          color("outer", &C::Border::outer),
      };
      static const registry::Fields<C::Overview> overview{
          color("background_tint", &C::Overview::backgroundTint),
          color("workspace_background", &C::Overview::workspaceBackground),
          color("badge", &C::Overview::badge),
          color("shadow", &C::Overview::shadow),
      };
      static const registry::Fields<C::TabBar> tabBar{
          color("background", &C::TabBar::background),
          color("text", &C::TabBar::text),
          color("active", &C::TabBar::active),
          color("active_text", &C::TabBar::activeText),
          color("active_unfocused", &C::TabBar::activeUnfocused),
          color("active_unfocused_text", &C::TabBar::activeUnfocusedText),
          color("urgent", &C::TabBar::urgent),
          color("urgent_text", &C::TabBar::urgentText),
          color("tab_gap", &C::TabBar::tabGap),
      };
      static const registry::Fields<C> fields{
          color("background", &C::background),
          color("text_primary", &C::textPrimary),
          color("text_muted", &C::textMuted),
          color("accent_primary", &C::accentPrimary),
          color("accent_secondary", &C::accentSecondary),
          color("warning", &C::warning),
          color("error", &C::error),
          color("insert_hint", &C::insertHint),
          color("backdrop", &C::backdrop),
          color("shadow", &C::shadow),
          registry::table("border", &C::border, border),
          registry::table("overview", &C::overview, overview),
          registry::table("tab_bar", &C::tabBar, tabBar),
          registry::table("title_bar", &C::titleBar, titleBar),
      };
      return fields;
    }

    // A compositor action, as a keybind names it. Scratchpads it names must already be declared.
    std::optional<Keybind> parseActionKey(const toml::node& node, const std::string& path, const Config& loaded) {
      const auto value = node.value<std::string>();
      if (!value) {
        warnAt(node.source(), "{} must be a string", path);
        return std::nullopt;
      }
      Keybind bind;
      if (!parseAction(*value, bind)) {
        warnAt(node.source(), R"(invalid {} "{}")", path, *value);
        return std::nullopt;
      }
      if (const auto invalid =
              scratchpadSelectorError(loaded, bind).or_else([&] { return effectActionError(loaded, bind); })) {
        warnAt(node.source(), "ignoring {} ({})", path, *invalid);
        return std::nullopt;
      }
      return bind;
    }

    template <typename T>
    registry::Field<T> optionalActionField(std::string_view name, std::optional<Keybind> T::* member) {
      auto reader =
          [member](const toml::node& node, const std::string& path, T& target, registry::ReadContext& context) {
            if (const auto value = node.value<std::string>(); value && value->empty()) {
              target.*member = std::nullopt;
              return;
            }
            if (auto bind = parseActionKey(node, path, context.loaded)) {
              target.*member = std::move(*bind);
            }
          };
      auto defaultJson = [member](const T& defaults) -> nlohmann::ordered_json {
        const auto& bind = defaults.*member;
        if (!bind) {
          return nullptr;
        }
        for (const ActionSpec& spec : actionSpecs()) {
          if (spec.action == bind->action) {
            return std::string(spec.name);
          }
        }
        return nullptr;
      };
      return registry::custom<T>(
          name, registry::KeyDescription("string").withFormat("action"), std::move(reader), std::move(defaultJson)
      );
    }

    const registry::Fields<Config::Appearance>& appearanceFields() {
      using registry::boolean;
      using registry::integer;
      using registry::real;
      using A = Config::Appearance;
      static const registry::Fields<A::TitleBar::Actions> titleBarActions{
          optionalActionField("double_click", &A::TitleBar::Actions::doubleClick),
          optionalActionField("middle_click", &A::TitleBar::Actions::middleClick),
          optionalActionField("right_click", &A::TitleBar::Actions::rightClick),
          optionalActionField("scroll_up", &A::TitleBar::Actions::scrollUp),
          optionalActionField("scroll_down", &A::TitleBar::Actions::scrollDown),
      };
      static const registry::Fields<A::TitleBar> titleBar{
          registry::choice(
              "mode", &A::TitleBar::mode,
              {{"forced", TitleBarMode::Forced},
               {"off", TitleBarMode::Off},
               {"on", TitleBarMode::On},
               {"negotiated", TitleBarMode::Negotiated}}
          ),
          integer("height", 16, 128, &A::TitleBar::height),
          integer("button_corner_radius", -1, 100, &A::TitleBar::buttonCornerRadius),
          integer("button_size", -1, 128, &A::TitleBar::buttonSize),
          integer("button_gap", 0, 100, &A::TitleBar::buttonGap),
          integer("button_padding", -1, 100, &A::TitleBar::buttonPadding),
          registry::choice(
              "button_glyph", &A::TitleBar::buttonGlyph,
              {
                  {.name = "always", .value = TitleBarButtonGlyph::Always},
                  {.name = "hover", .value = TitleBarButtonGlyph::Hover},
                  {.name = "never", .value = TitleBarButtonGlyph::Never},
              }
          ),
          integer("button_glyph_size", -1, 128, &A::TitleBar::buttonGlyphSize),
          real("button_glyph_stroke", -1.0, 16.0, &A::TitleBar::buttonGlyphStroke),
          boolean("button_background", &A::TitleBar::buttonBackground),
          registry::text("font", &A::TitleBar::font),
          registry::choice("title_align", &A::TitleBar::titleAlign, titleAligns()),
          registry::choice(
              "button_position", &A::TitleBar::buttonPosition,
              {
                  {.name = "left", .value = TitleBarButtonSide::Left},
                  {.name = "right", .value = TitleBarButtonSide::Right},
              }
          ),
          registry::custom<A::TitleBar>(
              "buttons", registry::KeyDescription("string_array").withValues(titleBarButtonNames()),
              [](const toml::node& node, const std::string& path, A::TitleBar& target, registry::ReadContext&) {
                if (auto buttons = parseTitleBarButtons(node, path)) {
                  target.buttons = std::move(*buttons);
                }
              },
              [](const A::TitleBar& defaults) { return titleBarButtonsJson(defaults.buttons); }
          ),
          registry::table("actions", &A::TitleBar::actions, titleBarActions),
      };
      static const registry::Fields<A::Blur> blur{
          boolean("enabled", &A::Blur::enabled),          boolean("client_requests", &A::Blur::clientRequests),
          boolean("optimized", &A::Blur::optimized),      boolean("include_title_bar", &A::Blur::includeTitleBar),
          integer("passes", 0, 8, &A::Blur::passes),      integer("radius", 0, 100, &A::Blur::radius),
          real("noise", 0.0, 1.0, &A::Blur::noise),       real("brightness", 0.0, 2.0, &A::Blur::brightness),
          real("contrast", 0.0, 2.0, &A::Blur::contrast), real("saturation", 0.0, 2.0, &A::Blur::saturation),
      };
      static const registry::Fields<A::Shadow> shadow{
          boolean("enabled", &A::Shadow::enabled),
          integer("softness", 0, 200, &A::Shadow::softness),
          integer("offset_x", -200, 200, &A::Shadow::offsetX),
          integer("offset_y", -200, 200, &A::Shadow::offsetY),
      };
      static const registry::Fields<A::TabBar> tabBar{
          registry::choice(
              "position", &A::TabBar::position,
              {
                  {.name = "top", .value = TabBarPosition::Top},
                  {.name = "bottom", .value = TabBarPosition::Bottom},
                  {.name = "left", .value = TabBarPosition::Left},
                  {.name = "right", .value = TabBarPosition::Right},
              }
          ),
          registry::choice(
              "attach", &A::TabBar::attach,
              {
                  {.name = "none", .value = TabBarAttach::None},
                  {.name = "joined", .value = TabBarAttach::Joined},
                  {.name = "framed", .value = TabBarAttach::Framed},
              }
          ),
          integer("height", 2, 400, &A::TabBar::height),
          registry::text("font", &A::TabBar::font),
          integer("padding", 0, 64, &A::TabBar::padding),
          integer("tab_gap", 0, 64, &A::TabBar::tabGap),
          integer("gap", -1, 500, &A::TabBar::gap),
          integer("corner_radius", -1, 100, &A::TabBar::cornerRadius),
          registry::text("title_format", &A::TabBar::titleFormat),
          registry::choice("title_align", &A::TabBar::titleAlign, titleAligns()),
          boolean("visible", &A::TabBar::visible),
          boolean("hide_when_single", &A::TabBar::hideWhenSingle),
          integer("max_tabs", 0, 64, &A::TabBar::maxTabs),
          registry::choice(
              "overflow", &A::TabBar::overflow,
              {
                  {.name = "scroll", .value = TabOverflow::Scroll},
                  {.name = "shrink", .value = TabOverflow::Shrink},
              }
          ),
      };
      static const registry::Fields<A> fields{
          integer("border_width", 0, 100, &A::borderWidth),
          integer("outer_border_width", 0, 100, &A::outerBorderWidth),
          integer("corner_radius", 0, 100, &A::cornerRadius),
          registry::choice(
              "corner_shape", &A::cornerShape,
              {
                  {.name = "smooth", .value = CornerShape::Smooth},
                  {.name = "circular", .value = CornerShape::Circular},
              }
          ),
          real("drag_opacity", 0.0, 1.0, &A::dragOpacity),
          boolean("prefer_no_csd", &A::preferNoCsd),
          boolean("opaque_fullscreen", &A::opaqueFullscreen),
          registry::table("blur", &A::blur, blur),
          registry::table("shadow", &A::shadow, shadow),
          registry::table("tab_bar", &A::tabBar, tabBar),
          registry::table("title_bar", &A::titleBar, titleBar),
      };
      return fields;
    }

    // Overview badge keys: printable ASCII, unique ignoring case.
    std::optional<std::string> parseShortcutKeys(const toml::node& node, const std::string& path) {
      auto value = node.value<std::string>();
      if (!value) {
        warnAt(node.source(), "ignoring {} (expected string)", path);
        return std::nullopt;
      }
      if (value->size() < 2) {
        warnAt(node.source(), "ignoring {} (expected at least 2 characters)", path);
        return std::nullopt;
      }

      std::string normalized;
      normalized.reserve(value->size());
      for (const unsigned char character : *value) {
        if (character < 0x21 || character > 0x7E) {
          warnAt(node.source(), "ignoring {} (invalid character 0x{:02X})", path, static_cast<unsigned int>(character));
          return std::nullopt;
        }
        const char lowered =
            character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
        if (normalized.contains(lowered)) {
          warnAt(
              node.source(), R"(ignoring {} (duplicate key "{}" ignoring ASCII case))", path,
              static_cast<char>(character)
          );
          return std::nullopt;
        }
        normalized.push_back(lowered);
      }
      return value;
    }

    const registry::Fields<Config::Overview>& overviewFields() {
      using registry::boolean;
      using registry::real;
      using O = Config::Overview;
      using S = O::Spread;
      static const registry::Fields<S> spread{
          boolean("all_workspaces", &S::allWorkspaces),   boolean("all_outputs", &S::allOutputs),
          boolean("workspace_strip", &S::workspaceStrip), real("strip_size", 0.25, 4.0, &S::stripSize),
          boolean("show_app_icon", &S::showAppIcon),
      };
      using W = O::Switcher;
      static const registry::Choices<SwitcherStyle> styles{
          {"carousel", SwitcherStyle::Carousel},
          {"grid", SwitcherStyle::Grid},
          {"compact", SwitcherStyle::Compact},
          {"icons", SwitcherStyle::Icons},
      };
      static const registry::Fields<W> switcher{
          registry::choice("style", &W::style, styles),    boolean("mru", &W::mru),
          boolean("show_caption", &W::showCaption),        boolean("show_count", &W::showCount),
          boolean("show_app_icon", &W::showAppIcon),       boolean("colorize_icons", &W::colorizeIcons),
          boolean("show_all_outputs", &W::showAllOutputs), boolean("current_workspace_only", &W::currentWorkspaceOnly),
      };
      static const registry::Fields<O> fields{
          registry::table("spread", &O::spread, spread),
          registry::table("switcher", &O::switcher, switcher),
          real("zoom", 0.1, 0.75, &O::zoom),
          real("scroll_factor_horizontal", 0.1, 10.0, &O::scrollFactorHorizontal),
          real("scroll_factor_vertical", 0.1, 10.0, &O::scrollFactorVertical),
          boolean("background_blur", &O::backgroundBlur),
          boolean("workspace_wallpaper", &O::workspaceWallpaper),
          boolean("shortcuts", &O::shortcuts),
          boolean("titles", &O::titles),
          boolean("close_buttons", &O::closeButtons),
          boolean("right_button_pan", &O::rightButtonPan),
          registry::custom<O>(
              "shortcut_keys", registry::KeyDescription("string"),
              [](const toml::node& node, const std::string& path, O& target, registry::ReadContext&) {
                if (auto keys = parseShortcutKeys(node, path)) {
                  target.shortcutKeys = std::move(*keys);
                }
              },
              [](const O& defaults) { return nlohmann::ordered_json(defaults.shortcutKeys); }
          ),
      };
      return fields;
    }

    const registry::Fields<Config::HotCorners>& hotCornerFields() {
      using Corners = Config::HotCorners;
      using Corner = Config::HotCorner;
      static const registry::Fields<Corner> corner{
          registry::boolean("enabled", &Corner::enabled),
          registry::integer("delay_ms", 0, 10000, &Corner::delayMs),
          registry::custom<Corner>(
              "action", registry::KeyDescription("string").withFormat("action"),
              [](const toml::node& node, const std::string& path, Corner& target, registry::ReadContext& context) {
                if (auto bind = parseActionKey(node, path, context.loaded)) {
                  target.action = std::move(*bind);
                }
              }
          ),
      };
      // Corners are ordered top-left, top-right, bottom-left, bottom-right.
      static const registry::Fields<Corners> fields{
          registry::table<Corners>(
              "top_left", [](auto& c) -> auto& { return c.corners[0]; }, corner
          ),
          registry::table<Corners>(
              "top_right", [](auto& c) -> auto& { return c.corners[1]; }, corner
          ),
          registry::table<Corners>(
              "bottom_left", [](auto& c) -> auto& { return c.corners[2]; }, corner
          ),
          registry::table<Corners>("bottom_right", [](auto& c) -> auto& { return c.corners[3]; }, corner),
      };
      return fields;
    }

    const registry::Fields<Config::HotEdges>& hotEdgeFields() {
      using Edges = Config::HotEdges;
      using Edge = Config::HotEdge;
      static const registry::Fields<Edge> edge{
          registry::boolean("enabled", &Edge::enabled),
          registry::integer("resistance_px", 1, 65535, &Edge::resistancePx),
          registry::custom<Edge>(
              "action", registry::KeyDescription("string").withFormat("action"),
              [](const toml::node& node, const std::string& path, Edge& target, registry::ReadContext& context) {
                if (auto bind = parseActionKey(node, path, context.loaded)) {
                  target.action = std::move(*bind);
                }
              }
          ),
          registry::boolean("overview", &Edge::overview),
      };
      // Edges are ordered left, right, top, bottom.
      static const registry::Fields<Edges> fields{
          registry::table<Edges>(
              "left", [](auto& e) -> auto& { return e.edges[0]; }, edge
          ),
          registry::table<Edges>(
              "right", [](auto& e) -> auto& { return e.edges[1]; }, edge
          ),
          registry::table<Edges>(
              "top", [](auto& e) -> auto& { return e.edges[2]; }, edge
          ),
          registry::table<Edges>("bottom", [](auto& e) -> auto& { return e.edges[3]; }, edge),
      };
      return fields;
    }

    const registry::Fields<Config::Workspaces>& workspaceSettingFields() {
      using W = Config::Workspaces;
      static const registry::Fields<W> fields{
          registry::boolean("back_and_forth", &W::backAndForth),
          registry::boolean("empty_above", &W::emptyAbove),
          registry::choice(
              "cross_output_switch", &W::crossOutputSwitch,
              {{.name = "focus", .value = CrossOutputSwitch::Focus}, {.name = "pull", .value = CrossOutputSwitch::Pull}}
          ),
          registry::boolean("skip_empty", &W::skipEmpty),
      };
      return fields;
    }

    const registry::Fields<Config::ScreenCast>& screenCastFields() {
      using S = Config::ScreenCast;
      static const registry::Fields<S> fields{
          registry::boolean("disable_dynamic_confirmation", &S::disableDynamicConfirmation),
      };
      return fields;
    }

    const registry::Fields<Config::General>& generalFields() {
      using registry::boolean;
      using G = Config::General;
      static const registry::Fields<G> fields{
          registry::choice(
              "mod_key", &G::modKey,
              {
                  {.name = "Super", .value = ModifierKey::Super},
                  {.name = "Logo", .value = ModifierKey::Super, .alias = true},
                  {.name = "Win", .value = ModifierKey::Super, .alias = true},
                  {.name = "Alt", .value = ModifierKey::Alt},
                  {.name = "Ctrl", .value = ModifierKey::Control},
                  {.name = "Control", .value = ModifierKey::Control, .alias = true},
                  {.name = "Shift", .value = ModifierKey::Shift},
              },
              registry::Case::Fold
          ),
          boolean("xwayland", &G::xwayland),
          boolean("xwayland_native_resolution", &G::xwaylandNativeResolution),
          boolean("xwayland_xsettings", &G::xwaylandXsettings),
          registry::text("xwayland_primary_output", &G::xwaylandPrimaryOutput),
          boolean("nvidia_sync_workaround", &G::nvidiaSyncWorkaround),
          boolean("show_cheatsheet", &G::showCheatsheet),
          boolean("focus_on_activate", &G::focusOnActivate),
          boolean("attach_modal_dialogs", &G::attachModalDialogs),
          boolean("honor_restored_maximize", &G::honorRestoredMaximize),
          registry::strings("autostart", &G::autostart),
      };
      return fields;
    }

    void readEnvironmentVariables(Section& s, Config::Environment& environment) {
      std::vector<std::pair<std::string, std::string>> parsed;
      parsed.reserve(s.table().size());
      for (const auto& [key, value] : s.table()) {
        const auto entry = value.value<std::string>();
        if (!entry) {
          warnAt(value.source(), "ignoring environment.{} (expected string)", key.str());
          continue;
        }
        if (!isEnvironmentVariableName(key.str())) {
          warnAt(key.source(), R"(ignoring environment key "{}" (expected [A-Za-z_][A-Za-z0-9_]*))", key.str());
          continue;
        }
        if (std::ranges::find(kReservedEnvironmentNames, key.str()) != kReservedEnvironmentNames.end()) {
          warnAt(key.source(), "ignoring environment.{} (reserved by Umbriel)", key.str());
          continue;
        }
        if (entry->contains('\0')) {
          warnAt(value.source(), "ignoring environment.{} (value contains NUL)", key.str());
          continue;
        }
        parsed.emplace_back(std::string(key.str()), *entry);
      }
      environment.variables = std::move(parsed);
    }

    const registry::Fields<Config::Events>& eventFields() {
      using E = Config::Events;
      static const registry::Fields<E> fields{
          registry::text("lid_close", &E::lidClose),
          registry::text("lid_open", &E::lidOpen),
      };
      return fields;
    }

  } // namespace

  namespace {
    constexpr std::array<std::pair<std::string_view, TitleBarButton>, kTitleBarButtonCount> kTitleBarButtonNames{{
        {"minimize", TitleBarButton::Minimize},
        {"maximize", TitleBarButton::Maximize},
        {"close", TitleBarButton::Close},
    }};
  } // namespace

  std::vector<std::string_view> titleBarButtonNames() {
    return kTitleBarButtonNames | std::views::keys | std::ranges::to<std::vector>();
  }

  std::optional<std::vector<TitleBarButton>> parseTitleBarButtons(const toml::node& node, const std::string& path) {
    const std::vector<std::string_view> names = titleBarButtonNames();
    const auto* array = node.as_array();
    if (array == nullptr) {
      warnAt(node.source(), "ignoring {} (expected an array of {})", path, registry::quotedList(names));
      return std::nullopt;
    }
    std::vector<TitleBarButton> buttons;
    for (const toml::node& entry : *array) {
      const auto* value = entry.as_string();
      const auto* const found = value != nullptr
          ? std::ranges::find(kTitleBarButtonNames, value->get(), &std::pair<std::string_view, TitleBarButton>::first)
          : kTitleBarButtonNames.end();
      if (found == kTitleBarButtonNames.end()) {
        warnAt(entry.source(), "ignoring {} entry (expected {})", path, registry::quotedList(names));
        continue;
      }
      if (std::ranges::contains(buttons, found->second)) {
        warnAt(entry.source(), R"(ignoring repeated {} entry "{}")", path, found->first);
        continue;
      }
      buttons.push_back(found->second);
    }
    return buttons;
  }

  nlohmann::ordered_json titleBarButtonsJson(const std::vector<TitleBarButton>& buttons) {
    nlohmann::ordered_json names = nlohmann::ordered_json::array();
    for (const TitleBarButton button : buttons) {
      names.push_back(kTitleBarButtonNames[static_cast<size_t>(button)].first);
    }
    return names;
  }

  registry::Field<Config> colorsTable() { return registry::table("colors", &Config::colors, colorFields()); }

  registry::Field<Config> appearanceTable() {
    return registry::table("appearance", &Config::appearance, appearanceFields());
  }

  registry::Field<Config> overviewTable() { return registry::table("overview", &Config::overview, overviewFields()); }

  registry::Field<Config> hotCornersTable() {
    return registry::table("hot_corners", &Config::hotCorners, hotCornerFields());
  }

  registry::Field<Config> hotEdgesTable() { return registry::table("hot_edges", &Config::hotEdges, hotEdgeFields()); }

  registry::Field<Config> generalTable() { return registry::table("general", &Config::general, generalFields()); }

  registry::Field<Config> environmentTable() {
    return registry::map<Config>(
        "environment", registry::KeyDescription("string"),
        [](Section& s, Config& c, registry::ReadContext&) { readEnvironmentVariables(s, c.environment); }, {}, "table"
    );
  }

  registry::Field<Config> eventsTable() { return registry::table("events", &Config::events, eventFields()); }

  registry::Field<Config> workspaceSettingsTable() {
    return registry::table("workspaces", &Config::workspaces, workspaceSettingFields());
  }

  registry::Field<Config> screenshotTable() {
    using S = Config::Screenshot;
    static const registry::Choices<RegionModifier> modifiers{
        {"none", RegionModifier::None}, {"super", RegionModifier::Super}, {"ctrl", RegionModifier::Ctrl},
        {"alt", RegionModifier::Alt},   {"shift", RegionModifier::Shift}, {"space", RegionModifier::Space},
    };
    static const registry::Fields<S> fields{
        registry::text("path", &S::path),
        registry::boolean("freeze_screen", &S::freezeScreen),
        registry::boolean("confirm_region", &S::confirmRegion),
        registry::choice("region_modifier", &S::regionModifier, modifiers),
        registry::real("region_border_width", 0.0, 20.0, &S::regionBorderWidth),
        registry::real("region_dim_opacity", 0.0, 1.0, &S::regionDimOpacity),
        registry::boolean("show_region_hint", &S::showRegionHint),
        registry::boolean("show_region_dimensions", &S::showRegionDimensions),
        registry::boolean("copy_to_clipboard", &S::copyToClipboard),
        registry::boolean("save_to_file", &S::saveToFile),
    };
    return registry::table("screenshot", &Config::screenshot, fields);
  }

  registry::Field<Config> screencastTable() {
    return registry::table("screencast", &Config::screenCast, screenCastFields());
  }

} // namespace umbriel
