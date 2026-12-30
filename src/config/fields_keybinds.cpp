// [keybinds], and the warning for binds the mouse scroll button takes over.

#include "config/action_parse.h"
#include "config/chord.h"
#include "config/fields.h"
#include "config/global_shortcuts.h"
#include "config/store.h"

extern "C" {
#include <wlr/types/wlr_keyboard.h>
}

// clang-format off
#include <xkbcommon/xkbcommon.h>
// clang-format on

#include <algorithm>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    // Defaults to native (DRM, Mod = Super) so CLI subcommands like `config validate` and tests do not flip Mod to Alt
    // just because they run inside a graphical terminal. Compositor startup sets this once before loading config.
    bool g_nestedSession = false;
  } // namespace

  bool nestedSession() { return g_nestedSession; }
  void setNestedSession(bool nested) { g_nestedSession = nested; }

  uint32_t GeneralConfig::modMask() const {
    switch (modKey.value_or(nestedSession() ? ModifierKey::Alt : ModifierKey::Super)) {
    case ModifierKey::Super:
      return WLR_MODIFIER_LOGO;
    case ModifierKey::Alt:
      return WLR_MODIFIER_ALT;
    case ModifierKey::Control:
      return WLR_MODIFIER_CTRL;
    case ModifierKey::Shift:
      return WLR_MODIFIER_SHIFT;
    }
    return WLR_MODIFIER_LOGO;
  }

  std::string_view GeneralConfig::modKeyName() const {
    switch (modKey.value_or(nestedSession() ? ModifierKey::Alt : ModifierKey::Super)) {
    case ModifierKey::Super:
      return "Super";
    case ModifierKey::Alt:
      return "Alt";
    case ModifierKey::Control:
      return "Ctrl";
    case ModifierKey::Shift:
      return "Shift";
    }
    return "Super";
  }

  namespace {

    // The keys a keybind written as a table takes besides its chord.
    struct KeybindOptions {
      std::optional<std::string> action;
      std::optional<std::string> release;
      bool repeat = true;
      bool allowWhenLocked = false;
      bool allowWhenInhibited = false;
      int cooldownMs = 0;
      std::string submap;
    };

    const registry::Fields<KeybindOptions>& keybindFields() {
      using K = KeybindOptions;
      static const registry::Fields<K> fields{
          // Missing or non-string actions are reported against the whole bind.
          registry::custom<K>(
              "action", registry::KeyDescription("string").withFormat("action"),
              [](const toml::node& node, const std::string&, K& target, registry::ReadContext&) {
                target.action = node.value<std::string>();
              }
          ),
          registry::custom<K>(
              "release", registry::KeyDescription("string").withFormat("action"),
              [](const toml::node& node, const std::string&, K& target, registry::ReadContext&) {
                target.release = node.value<std::string>();
              }
          ),
          registry::boolean("repeat", &K::repeat),
          registry::boolean("allow_when_locked", &K::allowWhenLocked),
          registry::boolean("allow_when_inhibited", &K::allowWhenInhibited),
          registry::integer("cooldown_ms", 0, 3600000, &K::cooldownMs),
          registry::text("submap", &K::submap),
      };
      return fields;
    }

    void readKeybinds(Section& section, Config& loaded, registry::ReadContext& context) {
      std::vector<Keybind> configured;
      const auto modifiers = [mod = loaded.general.modMask()](const Keybind& bind) {
        return bind.modifiers | (bind.useMod ? mod : 0);
      };
      auto sameChord = [&](const Keybind& left, const Keybind& right) {
        return left.submap == right.submap
            && modifiers(left) == modifiers(right)
            && left.modifierOnly == right.modifierOnly
            && left.keysym == right.keysym
            && left.wheel == right.wheel
            && left.mouseButton == right.mouseButton;
      };
      auto hasKeybindKey = [](const toml::table& tbl, std::string_view key) {
        const auto* kb = tbl.get_as<toml::table>("keybinds");
        return kb != nullptr && kb->contains(key);
      };
      // Process base entries before persisted overrides, and persisted overrides before runtime overrides, so a later
      // layer always wins even when two keys spell the same chord differently (e.g. "Mod+Space" vs "Super+Space").
      auto layerOf = [&](std::string_view key) -> int {
        if (hasKeybindKey(configStore().overrides(), key)) {
          return 2;
        }
        if (hasKeybindKey(configStore().persistedOverrides(), key)) {
          return 1;
        }
        return 0;
      };
      auto processEntry = [&](const toml::key& key, const toml::node& entry, bool isOverride) {
        const std::string chord(key.str());
        if (!entry.is_table()) {
          if (const auto text = entry.value<std::string>(); text && *text == "unbind") {
            Keybind binding;
            if (!parseChord(chord, binding)) {
              warnAt(key.source(), "ignoring keybind '{}' (bad chord)", chord);
              return;
            }
            // Config-time tombstone: remove both press and release phases in this submap without inserting a live bind.
            std::erase_if(configured, [&](const Keybind& existing) { return sameChord(existing, binding); });
            std::erase_if(loaded.keybinds, [&](const Keybind& existing) { return sameChord(existing, binding); });
            return;
          }
        }

        KeybindOptions options;
        bool hasSubmapAfter = false;

        if (const auto* tbl = entry.as_table()) {
          Section bind(*tbl, "keybinds." + chord, configStore().mutableDiagnostics());
          registry::readFields(bind, keybindFields(), options, context);
          const toml::node* submapNode = bind.node("submap");
          hasSubmapAfter = submapNode != nullptr && submapNode->is_string();
          bool invalidAction = false;
          for (const std::string_view field : {"action", "release"}) {
            if (const toml::node* node = bind.node(field); node != nullptr && !node->is_string()) {
              warnAt(node->source(), "ignoring keybind '{}' ('{}' must be a string)", chord, field);
              invalidAction = true;
            }
          }
          if (invalidAction) {
            return;
          }
          if (!options.action && !options.release) {
            warnAt(entry.source(), "ignoring keybind '{}' (table needs an 'action' or 'release' string)", chord);
            return;
          }
        } else {
          options.action = entry.value<std::string>();
          if (!options.action) {
            warnAt(entry.source(), "ignoring keybind '{}' (expected string or table)", chord);
            return;
          }
        }

        if (hasSubmapAfter && !validSubmapName(options.submap)) {
          warnAt(
              entry.source(),
              "ignoring keybind '{}' (submap must be a non-empty name without ']' and may not be 'disable')", chord
          );
          return;
        }

        Keybind binding;
        if (!parseChord(chord, binding)) {
          warnAt(key.source(), "ignoring keybind '{}' (bad chord)", chord);
          return;
        }
        if (options.release && (binding.wheel != WheelDirection::None || binding.modifierOnly)) {
          warnAt(key.source(), "ignoring keybind '{}' (release requires a keyboard key or mouse button)", chord);
          return;
        }
        if (hasSubmapAfter) {
          binding.submapAfter = SubmapArg{.name = std::move(options.submap)};
        }
        binding.repeat = options.repeat && !binding.modifierOnly && !binding.submapAfter.has_value();
        binding.allowWhenLocked = options.allowWhenLocked;
        binding.allowWhenInhibited = options.allowWhenInhibited;
        binding.cooldownMs = options.cooldownMs;
        // Validate both phases before replacing an inherited entry.
        std::vector<Keybind> phases;
        auto addPhase = [&](const std::string& action, bool onRelease) {
          Keybind phase = binding;
          phase.onRelease = onRelease;
          phase.repeat = phase.repeat && !onRelease;
          if (const auto parsed = parseAction(action, phase); !parsed) {
            // ConfigStore tells warnings apart by message, so the text must include the rejected action
            // (keybindOverridesRejectDifferentInvalidArguments).
            const auto reason = parsed.spec != nullptr
                ? std::format("invalid arguments in '{}'; usage: {}", action, parsed.spec->usage())
                : std::format("unknown action '{}'", action);
            warnAt(key.source(), "ignoring keybind '{}' ({})", chord, reason);
            return false;
          }
          if (onRelease && isPointerDragAction(phase.action)) {
            warnAt(key.source(), "ignoring keybind '{}' ({} requires a press binding)", chord, action);
            return false;
          }
          if (const auto invalid =
                  scratchpadSelectorError(loaded, phase).or_else([&] { return effectActionError(loaded, phase); })) {
            warnAt(key.source(), "ignoring keybind '{}' ({})", chord, *invalid);
            return false;
          }
          phases.push_back(std::move(phase));
          return true;
        };
        if ((options.action && !addPhase(*options.action, false))
            || (options.release && !addPhase(*options.release, true))) {
          return;
        }

        if (!isOverride
            && std::ranges::any_of(configured, [&](const Keybind& existing) { return sameChord(existing, binding); })) {
          warnAt(key.source(), "duplicate keybind {}", chord);
        }
        std::erase_if(configured, [&](const Keybind& existing) { return sameChord(existing, binding); });
        configured.push_back(binding);
        std::erase_if(loaded.keybinds, [&](const Keybind& existing) { return sameChord(existing, binding); });
        for (auto& phase : phases) {
          loaded.keybinds.push_back(std::move(phase));
        }
      };

      struct Entry {
        const toml::key* key;
        const toml::node* value;
        std::pair<int, size_t> rank;
      };
      std::vector<Entry> entries;
      entries.reserve(section.table().size());
      for (const auto& [key, entry] : section.table()) {
        const int layer = layerOf(key.str());
        const auto it = context.keybindLayers.find(key.str());
        const size_t file = layer == 0 && it != context.keybindLayers.end() ? it->second : 0;
        entries.push_back({&key, &entry, {layer, file}});
      }
      std::ranges::stable_sort(entries, {}, &Entry::rank);
      for (const auto& entry : entries) {
        processEntry(*entry.key, *entry.value, entry.rank.first > 0);
      }
    }

  } // namespace

  registry::Field<Config> keybindsTable() {
    return registry::map<Config>(
        "keybinds", registry::KeyDescription("string_or_table").withFormat("action"), readKeybinds, [] {
          registry::Descriptions keys;
          registry::describeFields(keybindFields(), KeybindOptions{}, "", keys);
          return keys;
        }()
    );
  }

  registry::Field<Config> globalShortcutsTable() {
    using registry::KeyDescription;
    return registry::handRead<Config>(
        "global_shortcuts", KeyDescription("map"),
        [] {
          registry::Descriptions keys{KeyDescription("map"), KeyDescription("string").withFormat("chord")};
          keys[0].path = ".<name>";
          keys[1].path = ".<name>.<name>";
          return keys;
        }(),
        [](Section& root, Config& loaded, registry::ReadContext&) {
          const auto* node = root.take("global_shortcuts");
          if (node == nullptr) {
            return;
          }
          const auto* applications = node->as_table();
          if (applications == nullptr) {
            root.error(*node, "global_shortcuts must be a table of application tables");
            return;
          }
          for (const auto& [application, entries] : *applications) {
            const std::string path = std::format("global_shortcuts.{}", application.str());
            if (!validGlobalShortcutId(application.str())) {
              errorAt(application.source(), "{} requires a non-empty application ID of at most 256 bytes", path);
              continue;
            }
            const auto* shortcuts = entries.as_table();
            if (shortcuts == nullptr) {
              errorAt(entries.source(), "{} must be a table of shortcut IDs", path);
              continue;
            }
            for (const auto& [id, value] : *shortcuts) {
              const std::string key = std::format("{}.{}", path, id.str());
              if (!validGlobalShortcutId(id.str())) {
                errorAt(id.source(), "{} requires a non-empty shortcut ID of at most 256 bytes", key);
                continue;
              }
              const auto chord = value.value<std::string>();
              // The server resolves symbolic Mod; any supported mask validates its syntax here.
              if (!chord) {
                errorAt(value.source(), "{} must be a string", key);
              } else if (!chord->empty() && !parseGlobalShortcutOverride(*chord, WLR_MODIFIER_LOGO)) {
                errorAt(value.source(), "{} must be a keyboard chord or an empty string to disable it", key);
              } else {
                loaded.globalShortcuts[std::string(application.str())][std::string(id.str())] = *chord;
              }
            }
          }
        }
    );
  }

  // libinput swallows the scroll button while it turns motion into scrolling, but a press released without any
  // motion still reaches the compositor as a click, so a bind on that button fires only in that case.
  void warnScrollButtonBinds(const Config& loaded) {
    const auto report = [&loaded](std::optional<uint32_t> button, std::string_view context) {
      if (!button) {
        return;
      }
      if (std::ranges::none_of(loaded.keybinds, [&](const Keybind& bind) { return bind.mouseButton == *button; })) {
        return;
      }
      const char* name = mouseButtonName(*button);
      warnNoSrc(
          "{} claims {} for scrolling, so binds on it fire only when it is released without motion", context,
          name != nullptr ? name : "it"
      );
    };
    report(loaded.input.mouse.scrollButton, "input.mouse.scroll_button");
    for (const InputConfig::Device& device : loaded.input.devices) {
      report(device.scrollButton, "input.device.scroll_button");
    }
  }

} // namespace umbriel
