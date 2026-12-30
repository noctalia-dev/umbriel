// [[scratchpad]], [[window_rule]], [[layer_rule]], and [[security_context_rule]].

#include "config/fields.h"
#include "config/store.h"
#include "config/workspaces.h"

#include <algorithm>
#include <format>
#include <limits>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {

    const registry::Fields<ScratchpadConfig>& scratchpadFields() {
      static const registry::Fields<ScratchpadConfig> fields{
          registry::checked<ScratchpadConfig>(
              "name", registry::KeyDescription("string"),
              [](const toml::node& node, const std::string& path, ScratchpadConfig& target, registry::ReadContext&) {
                const auto name = node.value<std::string>();
                if (!name) {
                  errorAt(node.source(), "{} must be a string", path);
                } else if (name->empty()) {
                  errorAt(node.source(), "{} must not be empty", path);
                } else if (*name == kImplicitScratchpad) {
                  errorAt(node.source(), "{} 'default' is reserved for the implicit scratchpad", path);
                } else {
                  target.name = *name;
                  return true;
                }
                return false;
              }
          ),
          registry::text("spawn_when_empty", &ScratchpadConfig::spawnWhenEmpty),
          registry::boolean("hide_when_empty", &ScratchpadConfig::hideWhenEmpty),
          registry::boolean("proportional_size", &ScratchpadConfig::proportionalSize),
          registry::boolean("modal", &ScratchpadConfig::modal),
          registry::boolean("sticky", &ScratchpadConfig::sticky),
          registry::boolean("capture_launches", &ScratchpadConfig::captureLaunches),
          registry::table("layout", &ScratchpadConfig::layout, workspaceLayoutFields()),
      };
      return fields;
    }

    bool acceptScratchpad(
        Section& keys, const toml::node& entry, ScratchpadConfig& scratchpad, Config& loaded, registry::ReadContext&,
        bool fieldsAccepted
    ) {
      if (!fieldsAccepted) {
        return false;
      }
      const toml::node* nameNode = keys.node("name");
      if (nameNode == nullptr) {
        errorAt(entry.source(), "{} must set name", keys.name());
        return false;
      }
      if (std::ranges::any_of(loaded.scratchpads, [&](const ScratchpadConfig& existing) {
            return existing.name == scratchpad.name;
          })) {
        errorAt(nameNode->source(), "{}.name duplicates scratchpad name '{}'", keys.name(), scratchpad.name);
        return false;
      }
      return true;
    }

    // One pattern that does not compile rejects the whole rule, so a selector never matches less than it says.
    bool readRegexPatterns(const toml::node& node, const std::string& path, RegexPatterns& target) {
      std::vector<std::string> patterns;
      if (const auto* array = node.as_array()) {
        for (const toml::node& entry : *array) {
          const auto value = entry.value<std::string>();
          if (!value) {
            warnAt(entry.source(), "ignoring {} (expected array of strings)", path);
            return false;
          }
          patterns.push_back(*value);
        }
      } else if (const auto value = node.value<std::string>()) {
        patterns.push_back(*value);
      } else {
        warnAt(node.source(), "ignoring {} (expected string or array of strings)", path);
        return false;
      }
      RegexPatterns compiled;
      for (std::string& pattern : patterns) {
        try {
          compiled.add(std::move(pattern));
        } catch (const std::regex_error& error) {
          warnAt(node.source(), "invalid regex in {}: {}", path, error.what());
          return false;
        }
      }
      target = std::move(compiled);
      return true;
    }

    template <typename T> registry::Field<T> regexField(std::string_view key, RegexPatterns T::* patterns) {
      return registry::checked<T>(
          key, registry::KeyDescription("string_or_string_array").withFormat("regex"),
          [patterns](const toml::node& node, const std::string& path, T& target, registry::ReadContext&) {
            return readRegexPatterns(node, path, target.*patterns);
          }
      );
    }

    // A match table with an unknown key or of the wrong type would select more than the rule meant to, so the rule is
    // dropped.
    template <typename T> bool rejectUnlessDeclared(const registry::Fields<T>& match, const toml::node& node) {
      const toml::table* table = node.as_table();
      return table != nullptr && registry::declaresAll(match, *table);
    }

    // `{ x, y, anchor }`, placed only when both coordinates are set and the anchor is valid.
    void parseDefaultPosition(const toml::node& node, const std::string& path, ResolvedWindowRule& rule) {
      const auto* table = node.as_table();
      if (table == nullptr) {
        warnAt(node.source(), "ignoring {} (expected table)", path);
        return;
      }
      static const registry::Choices<WindowPositionAnchor> anchors = [] {
        registry::Choices<WindowPositionAnchor> choices;
        for (const auto& [name, anchor] : kWindowPositionAnchorNames) {
          choices.push_back({.name = name, .value = anchor});
        }
        return choices;
      }();
      Section position(*table, path, configStore().mutableDiagnostics());
      std::optional<int> x;
      std::optional<int> y;
      position.integer("x", -100000, 100000, x).integer("y", -100000, 100000, y);
      std::optional<WindowPositionAnchor> anchor = WindowPositionAnchor::Center;
      if (const toml::node* anchorNode = position.take("anchor")) {
        anchor =
            registry::readChoice(position, *anchorNode, position.qualified("anchor"), anchors, registry::Case::Fold);
      }
      if (!x || !y) {
        warnAt(node.source(), "ignoring {} (x and y are required integers)", path);
      } else if (anchor) {
        rule.defaultPosition = WindowPosition{.x = *x, .y = *y, .anchor = *anchor};
      }
    }

    // A string that must not be empty.
    template <typename T>
    registry::Field<T> nonEmptyText(std::string_view key, std::optional<std::string> T::* member) {
      return registry::custom<T>(
          key, registry::KeyDescription("string"),
          [member](const toml::node& node, const std::string& path, T& target, registry::ReadContext&) {
            const auto value = node.value<std::string>();
            if (!value || value->empty()) {
              warnAt(node.source(), "ignoring {} (expected non-empty string)", path);
            } else {
              target.*member = *value;
            }
          }
      );
    }

    // An integer is a one-based position on the output; a non-empty string is an exact workspace name.
    std::optional<WorkspaceReference> workspaceReference(const toml::node& node, const std::string& path) {
      if (const auto value = node.value_exact<std::int64_t>()) {
        if (*value >= 1 && *value <= static_cast<std::int64_t>(kMaxWorkspaces)) {
          return WorkspaceIndex{static_cast<size_t>(*value)};
        }
      } else if (const auto name = node.value<std::string>(); name && !name->empty()) {
        return WorkspaceName{*name};
      }
      warnAt(node.source(), "ignoring {} (expected integer 1-{} or non-empty string)", path, kMaxWorkspaces);
      return std::nullopt;
    }

    // A rule curve key: a built-in easing, a [animation.beziers]/[animation.springs] name, or inline syntax.
    template <typename T>
    registry::Field<T> ruleCurveField(std::string_view key, std::optional<AnimationCurve> T::* member) {
      return registry::custom<T>(
          key, registry::KeyDescription("string").withFormat("curve"),
          [member](const toml::node& node, const std::string& path, T& target, registry::ReadContext& context) {
            const AnimationConfig& animation = context.loaded.animation;
            registry::assign(target.*member, parseCurve(node, path, animation.beziers, animation.springs));
          }
      );
    }

    const registry::Fields<WindowRuleMatch>& windowRuleMatchFields() {
      using registry::boolean;
      using registry::KeyDescription;
      using registry::strict;
      using M = WindowRuleMatch;
      // Any mistake in the match rejects the rule: one that selects less than it says would restyle other windows.
      static const registry::Fields<M> match{
          strict(regexField("app_id", &M::appIdPatterns)),
          strict(regexField("title", &M::titlePatterns)),
          strict(regexField("initial_title", &M::initialTitlePatterns)),
          strict(regexField("xdg_tag", &M::xdgTagPatterns)),
          strict(regexField("output", &M::outputPatterns)),
          registry::checked<M>(
              "workspace", KeyDescription("int_or_string").withRange(1, kMaxWorkspaces),
              [](const toml::node& node, const std::string& path, M& target, registry::ReadContext&) {
                target.matchWorkspace = workspaceReference(node, path);
                return target.matchWorkspace.has_value();
              }
          ),
          strict(regexField("sandbox_engine", &M::sandboxEnginePatterns)),
          strict(registry::choice("content_type", &M::matchContentType, contentTypes())),
          registry::checked<M>(
              "layout", KeyDescription("enum_or_array").withValues(registry::choiceNames(layoutModes())),
              [](const toml::node& node, const std::string& path, M& target, registry::ReadContext&) {
                const auto read = [&](const toml::node& entry) {
                  const auto name = entry.value<std::string_view>();
                  const auto mode = name ? layoutModeNamed(*name) : std::nullopt;
                  if (!mode) {
                    warnAt(
                        entry.source(), "ignoring {} (expected {})", path,
                        registry::quotedList(registry::choiceNames(layoutModes()))
                    );
                    return false;
                  }
                  target.matchLayouts.push_back(*mode);
                  return true;
                };
                if (const auto* array = node.as_array()) {
                  bool accepted = true;
                  for (const auto& entry : *array) {
                    accepted = read(entry) && accepted;
                  }
                  return accepted;
                }
                return read(node);
              }
          ),
          strict(boolean("is_focused", &M::matchFocused)),
          strict(boolean("is_floating", &M::matchFloating)),
          strict(boolean("is_fullscreen", &M::matchFullscreen)),
          strict(boolean("is_maximized", &M::matchMaximized)),
          strict(boolean("is_maximized_to_edges", &M::matchMaximizedToEdges)),
          strict(boolean("is_pinned", &M::matchPinned)),
          strict(boolean("is_scratchpad", &M::matchScratchpad)),
          strict(boolean("is_alone", &M::matchAlone)),
          strict(boolean("is_only_window", &M::matchOnlyWindow)),
          strict(boolean("is_dialog", &M::matchDialog)),
          strict(boolean("is_cast_target", &M::matchCastTarget)),
          strict(boolean("at_startup", &M::matchAtStartup)),
      };
      static const registry::Fields<M> fields{
          registry::table<M>(
              "match", [](auto& rule) -> auto& { return rule; }, match,
              [](const toml::node& node, M&, registry::ReadContext&) { return rejectUnlessDeclared(match, node); }
          ),
      };
      return fields;
    }

    const registry::Fields<ResolvedWindowRule>& windowRuleSettingFields() {
      using registry::boolean;
      using registry::color;
      using registry::custom;
      using registry::integer;
      using registry::KeyDescription;
      using registry::real;
      using W = ResolvedWindowRule;
      const auto self = [](auto& rule) -> auto& { return rule; };
      static const registry::Fields<W> floatingSize{
          real("width", 0.1, 1.0, &W::defaultFloatingWidth),
          real("height", 0.1, 1.0, &W::defaultFloatingHeight),
      };
      static const registry::Fields<W> floatingSizePx{
          integer("width", 1, 100000, &W::defaultFloatingWidthPx),
          integer("height", 1, 100000, &W::defaultFloatingHeightPx),
      };
      // Per-window [animation] overrides; the dotted keys mirror [animation]'s window-scoped sub-tables.
      static const registry::Fields<W> animationWindowsIn{
          boolean("enabled", &W::animationWindowsInEnabled),
          integer("duration_ms", 1, 10000, &W::animationWindowsInDurationMs),
          ruleCurveField("curve", &W::animationWindowsInCurve),
          registry::choice(
              "style", &W::animationWindowsInStyle,
              {{"popin", WindowAnimationStyle::Popin},
               {"zoom", WindowAnimationStyle::Zoom},
               {"slide", WindowAnimationStyle::Slide},
               {"fade", WindowAnimationStyle::Fade},
               {"none", WindowAnimationStyle::None}}
          ),
          real("scale", 0.1, 1.0, &W::animationWindowsInScale),
          optionalEffectField("effect", &W::animationWindowsInEffect),
      };
      static const registry::Fields<W> animationWindowsOut{
          boolean("enabled", &W::animationWindowsOutEnabled),
          integer("duration_ms", 1, 10000, &W::animationWindowsOutDurationMs),
          ruleCurveField("curve", &W::animationWindowsOutCurve),
          registry::choice(
              "style", &W::animationWindowsOutStyle,
              {{"fade", WindowAnimationStyle::Fade},
               {"slide", WindowAnimationStyle::Slide},
               {"popin", WindowAnimationStyle::Popin},
               {"zoom", WindowAnimationStyle::Zoom}}
          ),
          real("scale", 0.1, 1.0, &W::animationWindowsOutScale),
          optionalEffectField("effect", &W::animationWindowsOutEffect),
      };
      static const registry::Fields<W> animationWindowsMove{
          boolean("enabled", &W::animationWindowsMoveEnabled),
          integer("duration_ms", 1, 10000, &W::animationWindowsMoveDurationMs),
          ruleCurveField("curve", &W::animationWindowsMoveCurve),
          optionalEffectField("effect", &W::animationWindowsMoveEffect),
      };
      static const registry::Fields<W> animationWindowsResize{
          boolean("enabled", &W::animationWindowsResizeEnabled),
          integer("duration_ms", 1, 10000, &W::animationWindowsResizeDurationMs),
          ruleCurveField("curve", &W::animationWindowsResizeCurve),
      };
      static const registry::Fields<W> animationWindowsOpacity{
          boolean("enabled", &W::animationWindowsOpacityEnabled),
          integer("duration_ms", 1, 10000, &W::animationWindowsOpacityDurationMs),
          ruleCurveField("curve", &W::animationWindowsOpacityCurve),
      };
      static const registry::Fields<W> animationBorder{
          boolean("enabled", &W::animationBorderEnabled),
          integer("duration_ms", 1, 10000, &W::animationBorderDurationMs),
          ruleCurveField("curve", &W::animationBorderCurve),
          optionalEffectField("effect", &W::animationBorderEffect),
      };
      static const registry::Fields<W> animationDimUnfocused{
          boolean("enabled", &W::animationDimUnfocusedEnabled),
          integer("duration_ms", 1, 10000, &W::animationDimUnfocusedDurationMs),
          ruleCurveField("curve", &W::animationDimUnfocusedCurve),
          real("dim", 0.0, 1.0, &W::animationDimUnfocusedDim),
          optionalEffectField("effect", &W::animationDimUnfocusedEffect),
      };
      static const registry::Fields<W> animation{
          registry::table<W>("windows_in", self, animationWindowsIn),
          registry::table<W>("windows_out", self, animationWindowsOut),
          registry::table<W>("windows_move", self, animationWindowsMove),
          registry::table<W>("windows_resize", self, animationWindowsResize),
          registry::table<W>("windows_opacity", self, animationWindowsOpacity),
          registry::table<W>("border", self, animationBorder),
          registry::table<W>("dim_unfocused", self, animationDimUnfocused),
      };
      static const registry::Fields<W> settings{
          boolean("default_floating", &W::defaultFloating),
          boolean("default_fullscreen", &W::defaultFullscreen),
          boolean("default_maximize_to_edges", &W::defaultMaximizeToEdges),
          boolean("default_maximize", &W::defaultMaximize),
          boolean("default_focused", &W::defaultFocused),
          boolean("inherit_scratchpad", &W::inheritScratchpad),
          boolean("default_pinned", &W::defaultPinned),
          boolean("focus_on_activate", &W::focusOnActivate),
          boolean("windowed_fullscreen", &W::windowedFullscreen),
          boolean("attach_to_parent", &W::attachToParent),
          boolean("confine_pointer", &W::confinePointer),
          real("touchpad_scroll_factor", 0.1, 10.0, &W::touchpadScrollFactor),
          boolean("allow_shortcuts_inhibit", &W::allowShortcutsInhibit),
          boolean("background_render", &W::backgroundRender),
          boolean("block_capture", &W::blockCapture),
          boolean("block_move", &W::blockMove),
          boolean("tearing", &W::allowTearing),
          boolean("blur", &W::blur),
          boolean("blur_popups", &W::blurPopups),
          boolean("blur_client_requests", &W::blurClientRequests),
          boolean("blur_optimized", &W::blurOptimized),
          real("dim_behind", 0.0, 1.0, &W::dimBehind),
          real("opacity", 0.0, 1.0, &W::opacity),
          real("blur_ignore_alpha", 0.0, 1.0, &W::blurIgnoreAlpha),
          color("border_color_focused", &W::borderColorFocused),
          color("border_color_unfocused", &W::borderColorUnfocused),
          color("border_color_outer", &W::borderColorOuter),
          color("title_bar_background", &W::titleBarBackground),
          color("title_bar_background_unfocused", &W::titleBarBackgroundUnfocused),
          color("title_bar_text", &W::titleBarText),
          color("title_bar_text_unfocused", &W::titleBarTextUnfocused),
          color("title_bar_close", &W::titleBarClose),
          color("title_bar_close_glyph", &W::titleBarCloseGlyph),
          color("title_bar_close_glyph_hover", &W::titleBarCloseGlyphHover),
          color("title_bar_maximize", &W::titleBarMaximize),
          color("title_bar_maximize_glyph", &W::titleBarMaximizeGlyph),
          color("title_bar_maximize_glyph_hover", &W::titleBarMaximizeGlyphHover),
          color("title_bar_minimize", &W::titleBarMinimize),
          color("title_bar_minimize_glyph", &W::titleBarMinimizeGlyph),
          color("title_bar_minimize_glyph_hover", &W::titleBarMinimizeGlyphHover),
          registry::choice(
              "title_bar", &W::titleBar,
              {{"on", TitleBarMode::On},
               {"negotiated", TitleBarMode::Negotiated},
               {"forced", TitleBarMode::Forced},
               {"off", TitleBarMode::Off}}
          ),
          registry::custom<W>(
              "title_bar_buttons", registry::KeyDescription("string_array").withValues(titleBarButtonNames()),
              [](const toml::node& node, const std::string& path, W& target, registry::ReadContext&) {
                if (auto buttons = parseTitleBarButtons(node, path)) {
                  target.titleBarButtons = std::move(*buttons);
                }
              }
          ),
          integer("title_bar_height", 16, 128, &W::titleBarHeight),
          registry::text("title_bar_font", &W::titleBarFont),
          registry::choice(
              "title_bar_title_align", &W::titleBarTitleAlign,
              {{"left", TitleAlign::Left}, {"center", TitleAlign::Center}, {"right", TitleAlign::Right}}
          ),
          registry::choice(
              "title_bar_button_position", &W::titleBarButtonPosition,
              {{"left", TitleBarButtonSide::Left}, {"right", TitleBarButtonSide::Right}}
          ),
          integer("title_bar_button_corner_radius", -1, 100, &W::titleBarButtonCornerRadius),
          integer("title_bar_button_size", -1, 128, &W::titleBarButtonSize),
          integer("title_bar_button_gap", 0, 100, &W::titleBarButtonGap),
          integer("title_bar_button_padding", -1, 100, &W::titleBarButtonPadding),
          registry::choice(
              "title_bar_button_glyph", &W::titleBarButtonGlyph,
              {{"always", TitleBarButtonGlyph::Always},
               {"hover", TitleBarButtonGlyph::Hover},
               {"never", TitleBarButtonGlyph::Never}}
          ),
          integer("title_bar_button_glyph_size", -1, 128, &W::titleBarButtonGlyphSize),
          real("title_bar_button_glyph_stroke", -1.0, 16.0, &W::titleBarButtonGlyphStroke),
          boolean("title_bar_button_background", &W::titleBarButtonBackground),
          integer("border_width", 0, 100, &W::borderWidth),
          integer("outer_border_width", 0, 100, &W::outerBorderWidth),
          integer("corner_radius", 0, 100, &W::cornerRadius),
          boolean("shadow", &W::shadow),
          optionalEffectField("border_effect", &W::borderEffect),
          boolean("border_effect_unfocused", &W::borderUnfocused),
          optionalEffectField("window_effect", &W::windowEffect),
          optionalEffectField("backdrop_effect", &W::backdropEffect),
          registry::table<W>("animation", self, animation),
          registry::table<W>("default_floating_size", self, floatingSize),
          registry::table<W>("default_floating_size_px", self, floatingSizePx),
          registry::choice("vrr", &W::vrr, vrrModes()),
          registry::choice("hdr", &W::hdr, hdrModes()),
          registry::text("default_output", &W::defaultOutput),
          custom<W>(
              "default_position", KeyDescription("table"),
              [](const toml::node& node, const std::string& path, W& target, registry::ReadContext&) {
                parseDefaultPosition(node, path, target);
              },
              nullptr,
              [] {
                registry::Descriptions keys{
                    KeyDescription("int").withRange(-100000, 100000),
                    KeyDescription("int").withRange(-100000, 100000),
                    KeyDescription("enum").withValues(
                        {"top_left", "top_right", "bottom_left", "bottom_right", "top", "bottom", "left", "right",
                         "center"}
                    ),
                };
                keys[0].path = "x";
                keys[1].path = "y";
                keys[2].path = "anchor";
                keys[2].defaultValue = "center";
                return keys;
              }()
          ),
          integer("default_scrolling_extent_px", 1, 100000, &W::defaultScrollingExtentPx),
          real("default_scrolling_extent", 0.1, kMaxWideFraction, &W::defaultScrollingExtent),
          custom<W>(
              "default_workspace", KeyDescription("int_or_string").withRange(1, kMaxWorkspaces),
              [](const toml::node& node, const std::string& path, W& target, registry::ReadContext&) {
                if (auto reference = workspaceReference(node, path)) {
                  target.defaultWorkspace = std::move(reference);
                }
              }
          ),
          custom<W>(
              "default_scratchpad", KeyDescription("string"),
              [](const toml::node& node, const std::string& path, W& target, registry::ReadContext& context) {
                const auto value = node.value<std::string>();
                if (!value || value->empty()) {
                  warnAt(node.source(), "ignoring {} (expected non-empty string)", path);
                } else if (const auto invalid = scratchpadTargetError(context.loaded, *value)) {
                  warnAt(node.source(), "ignoring {} ({})", path, *invalid);
                } else {
                  target.defaultScratchpad = *value;
                }
              }
          ),
          nonEmptyText("default_scrolling_column", &W::defaultScrollingColumn),
          integer(
              "default_scrolling_column_order", std::numeric_limits<int>::min(), std::numeric_limits<int>::max(),
              &W::defaultScrollingColumnOrder
          ),
          registry::choice("default_column_display", &W::defaultColumnDisplay, columnDisplays()),
      };
      return settings;
    }

    const registry::Fields<WindowRule>& windowRuleFields() {
      static const registry::Fields<WindowRule> fields = [] {
        registry::Fields<WindowRule> all;
        registry::append(all, windowRuleMatchFields());
        registry::append(all, windowRuleSettingFields());
        return all;
      }();
      return fields;
    }

    // The rule's effects are recorded once its place in the array is known.
    bool acceptWindowRule(
        Section& keys, const toml::node&, WindowRule&, Config& loaded, registry::ReadContext& context,
        bool fieldsAccepted
    ) {
      if (!fieldsAccepted) {
        return false;
      }
      const size_t index = loaded.windowRules.size();
      recordRuleEffect(context, keys, "border_effect", EffectKind::Border, [&loaded, index] {
        loaded.windowRules[index].borderEffect.reset();
      });
      recordRuleEffect(context, keys, "window_effect", EffectKind::Window, [&loaded, index] {
        loaded.windowRules[index].windowEffect.reset();
      });
      recordRuleEffect(context, keys, "backdrop_effect", EffectKind::Backdrop, [&loaded, index] {
        loaded.windowRules[index].backdropEffect.reset();
      });
      const auto recordAnimationEffect = [&](std::string_view event, std::optional<std::string> WindowRule::* member) {
        const toml::node* animation = keys.node("animation");
        const toml::node* eventTable =
            animation != nullptr && animation->is_table() ? animation->as_table()->get(event) : nullptr;
        const toml::node* effect =
            eventTable != nullptr && eventTable->is_table() ? eventTable->as_table()->get("effect") : nullptr;
        if (effect == nullptr || !effect->is_string()) {
          return;
        }
        context.effectReferences.push_back({
            .context = keys.qualified(std::format("animation.{}.effect", event)),
            .name = *effect->value<std::string>(),
            .kind = EffectKind::Animation,
            .source = effect->source(),
            .clear = [&loaded, index, member] { loaded.windowRules[index].*member = std::nullopt; },
        });
      };
      recordAnimationEffect("windows_in", &WindowRule::animationWindowsInEffect);
      recordAnimationEffect("windows_out", &WindowRule::animationWindowsOutEffect);
      recordAnimationEffect("windows_move", &WindowRule::animationWindowsMoveEffect);
      recordAnimationEffect("border", &WindowRule::animationBorderEffect);
      recordAnimationEffect("dim_unfocused", &WindowRule::animationDimUnfocusedEffect);
      return true;
    }

    const registry::Choices<LayerShellLayer>& layerShellLayers() {
      static const registry::Choices<LayerShellLayer> choices{
          {.name = "background", .value = LayerShellLayer::Background},
          {.name = "bottom", .value = LayerShellLayer::Bottom},
          {.name = "top", .value = LayerShellLayer::Top},
          {.name = "overlay", .value = LayerShellLayer::Overlay},
      };
      return choices;
    }

    bool acceptLayerRule(
        Section& keys, const toml::node&, LayerRule&, Config& loaded, registry::ReadContext& context, bool accepted
    ) {
      if (accepted) {
        const size_t index = loaded.layerRules.size();
        recordRuleEffect(
            context, keys, "backdrop_effect", EffectKind::Backdrop,
            [&loaded, index] { loaded.layerRules[index].backdropEffect.reset(); }, EffectReferenceConstraint::PresetOnly
        );
      }
      return accepted;
    }

    const registry::Fields<LayerRule>& layerRuleFields() {
      using M = LayerRuleMatch;
      using L = ResolvedLayerRule;
      static const registry::Fields<M> match{
          regexField("namespace", &M::namespacePatterns),
          // As in window rules: a selector that quietly matches more than it says would restyle other surfaces.
          registry::strict(registry::choice("layer", &M::matchLayer, layerShellLayers())),
          registry::strict(registry::boolean("at_startup", &M::matchAtStartup)),
      };
      static const registry::Fields<LayerRule> fields = [] {
        registry::Fields<LayerRule> all;
        registry::append(
            all,
            registry::Fields<M>{registry::table<M>(
                "match", [](auto& rule) -> auto& { return rule; }, match,
                [](const toml::node& node, M&, registry::ReadContext&) { return rejectUnlessDeclared(match, node); }
            )}
        );
        registry::append(
            all,
            registry::Fields<L>{
                registry::real("dim_behind", 0.0, 1.0, &L::dimBehind),
                optionalEffectField("backdrop_effect", &L::backdropEffect),
                registry::integer("corner_radius", 0, 1000, &L::cornerRadius),
                registry::boolean("blur", &L::blur),
                registry::boolean("blur_popups", &L::blurPopups),
                registry::real("blur_ignore_alpha", 0.0, 1.0, &L::ignoreAlpha),
                registry::boolean("blur_optimized", &L::optimized),
                registry::boolean("block_capture", &L::blockCapture),
            }
        );
        return all;
      }();
      return fields;
    }

    // A selector that constrains nothing would grant the global to every restricted client.
    registry::Field<SecurityContextRule>
    securityPattern(std::string_view key, RegexPatterns SecurityContextRule::* member) {
      return registry::checked<SecurityContextRule>(
          key, registry::KeyDescription("string_or_string_array").withFormat("regex"),
          [member](
              const toml::node& node, const std::string& path, SecurityContextRule& target, registry::ReadContext&
          ) {
            RegexPatterns& parsed = target.*member;
            if (!readRegexPatterns(node, path, parsed)) {
              return false;
            }
            if (!parsed.constrains()) {
              warnAt(node.source(), "ignoring {} (expected non-empty string or array of strings)", path);
              return false;
            }
            return true;
          }
      );
    }

    // Any mistake rejects the whole entry: a rule missing its selector would apply to every restricted client.
    const registry::Fields<SecurityContextRule>& securityContextRuleFields() {
      using S = SecurityContextRule;
      static const registry::Fields<S> match{
          securityPattern("sandbox_engine", &S::sandboxEnginePatterns),
          securityPattern("app_id", &S::appIdPatterns),
      };
      static const registry::Fields<S> fields{
          registry::table<S>(
              "match", [](auto& rule) -> auto& { return rule; }, match,
              [](const toml::node& node, S&, registry::ReadContext&) {
                const toml::table* table = node.as_table();
                if (table == nullptr) {
                  return false;
                }
                if (!registry::declaresAll(match, *table)) {
                  warnAt(node.source(), "ignoring security_context_rule (unknown key in match)");
                  return false;
                }
                return true;
              }
          ),
          registry::strings("allow_globals", &S::allowGlobals),
      };
      return fields;
    }

    bool acceptSecurityContextRule(
        Section& keys, const toml::node& entry, SecurityContextRule& rule, Config&, registry::ReadContext&,
        bool fieldsAccepted
    ) {
      // The filter refuses this global regardless; warning here tells the user why.
      if (std::erase(rule.allowGlobals, "wp_security_context_manager_v1") > 0) {
        warnAt(
            entry.source(),
            "ignoring wp_security_context_manager_v1 in security_context_rule.allow_globals (nested contexts stay "
            "blocked)"
        );
      }
      bool valid = fieldsAccepted;
      if (rule.allowGlobals.empty()) {
        warnAt(entry.source(), "ignoring security_context_rule (allow_globals is empty)");
        valid = false;
      }
      if (!keys.allKeysKnown()) {
        warnAt(entry.source(), "ignoring security_context_rule (unknown key)");
        valid = false;
      }
      return valid;
    }

  } // namespace

  registry::Field<Config> scratchpadTable() {
    return registry::rules(
        "scratchpad", &Config::scratchpads, scratchpadFields(), registry::Shape::Error, acceptScratchpad
    );
  }

  registry::Field<Config> windowRuleTable() {
    return registry::rules(
        "window_rule", &Config::windowRules, windowRuleFields(), registry::Shape::Warning, acceptWindowRule
    );
  }

  registry::Field<Config> layerRuleTable() {
    return registry::rules(
        "layer_rule", &Config::layerRules, layerRuleFields(), registry::Shape::Warning, acceptLayerRule
    );
  }

  registry::Field<Config> securityContextRuleTable() {
    return registry::rules(
        "security_context_rule", &Config::securityContextRules, securityContextRuleFields(), registry::Shape::Warning,
        acceptSecurityContextRule
    );
  }

} // namespace umbriel
