#include "cli/ipc_print.h"

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>
#include <print>
#include <ranges>
#include <string>

namespace umbriel {

  namespace {
    std::string joinNames(const nlohmann::json& names) {
      std::string joined;
      for (const auto& name : names) {
        if (!joined.empty()) {
          joined += ", ";
        }
        joined += name.get<std::string>();
      }
      return joined.empty() ? "none" : joined;
    }

    void printGlobalShortcuts(const nlohmann::json& applications) {
      for (const auto& application : applications) {
        std::println(
            "{} ({})", application["application"].dump(-1, ' ', true),
            application["live"].get<bool>() ? "live" : "remembered"
        );
        for (const auto& shortcut : application["shortcuts"]) {
          std::println(
              "  {}: {} (candidate {}, {}, {}; session {}, pending {})", shortcut["id"].dump(-1, ' ', true),
              shortcut["trigger"].is_null() ? "-" : shortcut["trigger"].get<std::string>(),
              shortcut["candidate"].is_null() ? "-" : shortcut["candidate"].get<std::string>(),
              shortcut["source"].get<std::string>(), shortcut["conflict"].get<std::string>(),
              shortcut["session"].is_null() ? "none" : shortcut["session"].dump(), shortcut["pending"].get<bool>()
          );
          std::println("    {}", shortcut["description"].dump(-1, ' ', true));
        }
      }
    }

    // One human row per window entry; `focused-window` prints the same row for its reply.
    void printWindowRow(const nlohmann::json& entry) {
      const std::string appId = entry.value("app_id", "");
      const std::string title = entry.value("title", "");
      const std::string xdgTag = entry.value("xdg_tag", "");
      const std::string xdgTagSuffix = xdgTag.empty() ? "" : " [xdg_tag=" + xdgTag + "]";
      const std::string contentType = entry.value("content_type", "none");
      const std::string contentTypeSuffix = contentType == "none" ? "" : " [content_type=" + contentType + "]";
      const std::string scratchpad = entry.value("scratchpad", "");
      const std::string scratchpadSuffix = scratchpad.empty() ? "" : " [scratchpad=" + scratchpad + "]";
      const std::string_view minimizedSuffix = entry.value("minimized", false) ? " [minimized]" : "";
      std::println(
          "{}{}{}\t{}\t[{} {}x{}{:+}{:+}]{}{}{}{}",
          entry.value("focused", false) ? "*" : (entry.value("urgent", false) ? "!" : " "),
          entry.value("xwayland", false) ? "[Xwayland] " : "", appId.empty() ? "-" : appId, title.empty() ? "-" : title,
          entry.value("floating", false)     ? "float"
              : entry.value("tabbed", false) ? "tab"
                                             : "tile",
          entry.value("w", 0), entry.value("h", 0), entry.value("x", 0), entry.value("y", 0), xdgTagSuffix,
          contentTypeSuffix, scratchpadSuffix, minimizedSuffix
      );
    }

    void printWindows(const nlohmann::json& ok) {
      for (const auto& entry : ok) {
        printWindowRow(entry);
      }
    }

    void printEffects(const nlohmann::json& ok) {
      std::println("Presets\nNAME\tKIND\tSTATE\tOVERLAY");
      for (const auto& preset : ok.at("presets")) {
        std::println(
            "{}\t{}\t{}\t{}", preset.value("name", ""), preset.value("kind", ""), preset.value("state", ""),
            preset.value("overlay", "")
        );
      }
      std::println("\nPools\nNAME\tKIND\tPOLICY\tMEMBERS (held)");
      for (const auto& pool : ok.at("pools")) {
        std::string members;
        for (const auto& member : pool.at("members")) {
          if (!members.empty()) {
            members += ", ";
          }
          members += std::format("{} ({})", member.value("name", ""), member.value("held", size_t{0}));
        }
        std::println(
            "{}\t{}\t{}\t{}", pool.value("name", ""), pool.value("kind", ""), pool.value("policy", ""), members
        );
      }
      const auto printSlot = [](std::string_view owner, std::string_view kind, const nlohmann::json& slot) {
        std::println(
            "{}\t{}\t{}\t{}\t{}\t{}\t{}", owner, kind, slot.value("name", ""), slot.value("pool", ""),
            slot.value("source", ""), slot.value("suppressed", false) ? "yes" : "no", slot.value("overlay", "")
        );
      };
      std::println("\nCursor\nOWNER\tSLOT\tNAME\tPOOL\tSOURCE\tSUPPRESSED\tOVERLAY");
      printSlot("cursor", "cursor", ok.at("cursor"));
      std::println("\nOwners\nOWNER\tSLOT\tNAME\tPOOL\tSOURCE\tSUPPRESSED\tOVERLAY");
      for (const auto& owner : ok.at("owners")) {
        const std::string label = owner.value("type", "") == "window"
            ? "window " + owner.value("id", "") + " (" + owner.value("app_id", "") + ")"
            : "output " + owner.value("name", "");
        for (const auto& [kind, slot] : owner.at("slots").items()) {
          printSlot(label, kind, slot);
        }
      }
    }

    void printWorkspaces(const nlohmann::json& ok) {
      for (const auto& entry : ok) {
        const std::string output = entry.value("output", "");
        const std::string name = entry.value("name", "");
        const std::string layout = entry.value("layout", "unknown");
        std::println(
            "{} {}: {} [{}]{}", entry.value("active", false) ? "*" : " ", output.empty() ? "-" : output,
            name.empty() ? "-" : name, layout, entry.value("focused", false) ? " (focused)" : ""
        );
      }
    }

    void printSubmap(const nlohmann::json& ok) {
      if (!ok.is_string()) {
        return;
      }
      const std::string name = ok.get<std::string>();
      std::println("{}", name.empty() ? "unnamed" : name);
    }

    void printKeyboardLayouts(const nlohmann::json& ok) {
      const size_t currentIndex = ok.value("current_index", size_t{0});
      const auto& names = ok.at("names");
      for (size_t index = 0; index < names.size(); ++index) {
        const std::string name = names.at(index).get<std::string>();
        std::println("{} {}", index == currentIndex ? "*" : " ", name.empty() ? "-" : name);
      }
    }

    void printLayers(const nlohmann::json& ok) {
      for (const auto& entry : ok) {
        const std::string layer = entry.value("layer", "");
        const std::string ns = entry.value("namespace", "");
        const std::string output = entry.value("output", "");
        bool mapped = entry.value("mapped", false);
        std::println(
            "{}\t{}\t{}\t{}", layer, ns.empty() ? "-" : ns, output.empty() ? "-" : output, mapped ? "yes" : "no"
        );
      }
    }

    void printOutputName(const nlohmann::json& ok) { std::println("{}", ok.get<std::string>()); }

    // A string prints bare, so `config get` output feeds shell scripts; anything else prints as JSON.
    void printConfigValue(const nlohmann::json& ok) {
      const nlohmann::json& value = ok["value"];
      if (value.is_string()) {
        std::println("{}", value.get<std::string>());
      } else {
        std::println("{}", value.dump());
      }
    }

    void printOutputs(const nlohmann::json& ok) {
      bool first = true;
      for (const auto& output : ok) {
        if (!first) {
          std::println("");
        }
        first = false;
        std::println("{} \"{}\"", output.value("name", ""), output.value("description", ""));
        std::println("  Enabled: {}", output.value("enabled", false) ? "yes" : "no");
        std::println("  Power: {}", output.value("powered", false) ? "on" : "off");
        std::println("  Focused: {}", output.value("focused", false) ? "yes" : "no");
        const std::string workspace = output.value("active_workspace", "");
        std::println("  Active workspace: {}", workspace.empty() ? "-" : workspace);
        if (output.at("config_name").is_string()) {
          std::println("  Config name: \"{}\"", output.at("config_name").get<std::string>());
          std::string identity;
          for (const auto& [label, key] : {std::pair{"Make", "make"}, {"Model", "model"}, {"Serial", "serial"}}) {
            const std::string value = output.value(key, "");
            if (value.empty()) {
              continue;
            }
            if (!identity.empty()) {
              identity += "  ";
            }
            identity += std::format("{}: {}", label, value);
          }
          std::println("  {}", identity);
        }
        const auto& physical = output.at("physical_size");
        const int widthMm = physical.value("width_mm", 0);
        const int heightMm = physical.value("height_mm", 0);
        if (widthMm > 0 || heightMm > 0) {
          std::println("  Physical size: {}x{} mm", widthMm, heightMm);
        }
        const auto& position = output.at("position");
        std::println("  Position: {},{}", position.value("x", 0), position.value("y", 0));
        std::println("  Transform: {}", output.value("transform", "normal"));
        std::println("  Scale: {:f}", output.value("scale", 1.0));
        const auto& usable = output.at("usable_area");
        std::println(
            "  Usable area: {}x{}{:+}{:+}", usable.value("width", 0), usable.value("height", 0), usable.value("x", 0),
            usable.value("y", 0)
        );
        if (output.at("adaptive_sync").is_boolean()) {
          std::println("  Adaptive sync: {}", output.at("adaptive_sync").get<bool>() ? "enabled" : "disabled");
        }
        std::println("  HDR: {}", output.value("hdr_active", false) ? "on" : "off");
        if (const auto scanout = output.find("direct_scanout"); scanout != output.end() && scanout->is_object()) {
          if (scanout->value("active", false)) {
            const auto& window = scanout->at("window");
            if (window.is_object()) {
              std::println(
                  "  Direct scanout: active ({} \"{}\")", window.value("app_id", ""), window.value("title", "")
              );
            } else {
              std::println("  Direct scanout: active");
            }
          } else {
            std::string reason = scanout->value("reason", "");
            std::ranges::replace(reason, '_', ' ');
            std::println("  Direct scanout: inactive ({})", reason);
          }
        }
        const auto& modes = output.at("modes");
        if (modes.empty()) {
          continue;
        }
        std::println("  Modes:");
        for (const auto& mode : modes) {
          const bool preferred = mode.value("preferred", false);
          const bool current = mode.value("current", false);
          std::print(
              "    {}x{} @ {:.3f} Hz", mode.value("width", 0), mode.value("height", 0),
              mode.value("refresh_mhz", 0) / 1000.0
          );
          if (preferred && current) {
            std::print(" (preferred, current)");
          } else if (preferred) {
            std::print(" (preferred)");
          } else if (current) {
            std::print(" (current)");
          }
          std::println("");
        }
      }
    }

    void printColor(const nlohmann::json& ok) {
      const auto& renderer = ok.at("renderer");
      std::println(
          "color manager: {}, renderer input transform: {}, output transform: {}, timeline: {}",
          ok.value("color_manager", false) ? "yes" : "no",
          renderer.value("input_color_transform", false) ? "yes" : "no",
          renderer.value("output_color_transform", false) ? "yes" : "no",
          renderer.value("timeline", false) ? "yes" : "no"
      );
      for (const auto& output : ok.at("outputs")) {
        const std::string fallback = output.value("fallback_reason", "");
        std::println(
            "output {}: HDR mode {}, requested {}, active {}, format {}, {}, {}, SDR white {} cd/m2, SDR transfer {}",
            output.value("name", ""), output.value("hdr_mode", "off"),
            output.value("hdr_requested", false) ? "yes" : "no", output.value("hdr_active", false) ? "yes" : "no",
            output.value("render_format", "invalid"), output.value("transfer_function", "none"),
            output.value("primaries", "none"), output.value("sdr_white", 0.0), output.value("sdr_transfer", "gamma22")
        );

        if (!fallback.empty()) {
          std::println("  fallback: {}", fallback);
        }

        const std::string configuredProfile = output.value("color_profile", "none");
        const std::string resolvedProfile = output.value("color_profile_resolved", configuredProfile);
        std::println(
            "  color profile: {} (resolved {}), SDR gamut: {}, mapping staged: {}, vcgt staged: {}", configuredProfile,
            resolvedProfile, output.value("sdr_gamut", "native"),
            output.value("sdr_gamut_staged", false) ? "yes" : "no", output.value("vcgt_staged", false) ? "yes" : "no"
        );
        // A daemon that predates the characterization fields omits these keys,
        // so the printer degrades to the inert wording instead of throwing.
        const auto panelPrimaries = output.find("panel_primaries");
        const auto panelTransferValue = output.find("panel_transfer");
        const std::string panelTransfer = panelTransferValue != output.end() && panelTransferValue->is_string()
            ? panelTransferValue->get<std::string>()
            : "none";
        if (panelPrimaries != output.end() && panelPrimaries->is_object()) {
          const auto& red = panelPrimaries->at("red");
          const auto& green = panelPrimaries->at("green");
          const auto& blue = panelPrimaries->at("blue");
          const auto& white = panelPrimaries->at("white");
          std::println(
              "  panel primaries: r {:.4f},{:.4f} g {:.4f},{:.4f} b {:.4f},{:.4f} w {:.4f},{:.4f}; panel transfer: {}",
              red.at("x").get<double>(), red.at("y").get<double>(), green.at("x").get<double>(),
              green.at("y").get<double>(), blue.at("x").get<double>(), blue.at("y").get<double>(),
              white.at("x").get<double>(), white.at("y").get<double>(), panelTransfer
          );
        } else {
          std::println("  panel primaries: none; panel transfer: {}", panelTransfer);
        }

        const int configuredDepth = output.value("bit_depth", 8);
        const std::string format = output.value("render_format", "invalid");
        const std::string_view activeDepth = !output.value("enabled", false) ? "none"
            : format == "XR30" || format == "XB30"                           ? "10"
            : format == "XR24" || format == "XB24"                           ? "8"
                                                                             : "unknown";
        std::println("  bit depth: {} (configured {})", activeDepth, configuredDepth);

        if (output.value("enabled", false) && configuredDepth != 8) {
          const std::string bitFallback = output.value("bit_depth_fallback_reason", "");
          if (!bitFallback.empty()) {
            std::println("  10-bit SDR unavailable: {}", bitFallback);
          } else if (output.value("bit_depth_active", false)) {
            std::println("  10-bit SDR: active");
          }
        }

        std::println(
            "  supported transfer functions: {}; primaries: {}", joinNames(output.at("supported_transfer_functions")),
            joinNames(output.at("supported_primaries"))
        );
        if (output.at("mastering_luminance").is_object()) {
          const auto& luminance = output.at("mastering_luminance");
          std::println(
              "  output metadata: {} to {} cd/m2; MaxCLL: {}; MaxFALL: {}", luminance.value("min", 0.0),
              luminance.value("max", 0.0), output.value("max_cll", 0.0), output.value("max_fall", 0.0)
          );
        } else if (output.value("hdr_active", false)) {
          std::println(
              "  output metadata: luminance unavailable; MaxCLL: {}; MaxFALL: {}", output.value("max_cll", 0.0),
              output.value("max_fall", 0.0)
          );
        }
      }
      for (const auto& surface : ok.at("surfaces")) {
        std::println(
            "surface {}: {} ({}) {}, {}", surface.value("id", ""), surface.value("title", ""),
            surface.value("app_id", ""), surface.value("transfer_function", "none"), surface.value("primaries", "none")
        );
        if (surface.at("mastering_luminance").is_object()) {
          const auto& luminance = surface.at("mastering_luminance");
          std::println(
              "  mastering luminance: {} to {} cd/m2; MaxCLL: {}; MaxFALL: {}", luminance.value("min", 0.0),
              luminance.value("max", 0.0), surface.value("max_cll", 0), surface.value("max_fall", 0)
          );
        } else {
          std::println(
              "  mastering luminance: unset; MaxCLL: {}; MaxFALL: {}", surface.value("max_cll", 0),
              surface.value("max_fall", 0)
          );
        }
        std::println(
            "  mastering display primaries: {}", surface.at("mastering_display_primaries").is_object() ? "set" : "unset"
        );
      }
    }

    void printTearing(const nlohmann::json& ok) {
      std::println("tearing control: {}", ok.value("protocol", false) ? "yes" : "no");
      for (const auto& output : ok.at("outputs")) {
        const auto& presentationVsync = output.at("last_presentation_vsync");
        const auto& presentationPresented = output.at("last_presentation_presented");
        const std::string presentation = presentationPresented.is_boolean() && !presentationPresented.get<bool>()
            ? "not presented"
            : presentationVsync.is_boolean() ? (presentationVsync.get<bool>() ? "vsync" : "async")
                                             : "unknown";
        std::println(
            "output {}: allowed {}, requested {}, last commit {}, last presentation {}", output.value("name", ""),
            output.value("allowed", false) ? "yes" : "no", output.value("requested", false) ? "yes" : "no",
            output.value("last_commit_tearing", false) ? "async" : "regular", presentation
        );
        if (const std::string fallback = output.value("fallback_reason", ""); !fallback.empty()) {
          std::println("  fallback: {}", fallback);
        }
      }
      for (const auto& surface : ok.at("surfaces")) {
        std::string rule = "inherit";
        if (surface.at("rule_override").is_boolean()) {
          rule = surface.at("rule_override").get<bool>() ? "force" : "deny";
        }
        std::println(
            "surface {}: {} ({}) output {}, hint {}, rule {}, fullscreen {}, eligible {}", surface.value("id", ""),
            surface.value("title", ""), surface.value("app_id", ""), surface.value("output", ""),
            surface.value("hint", "vsync"), rule, surface.value("fullscreen", false) ? "yes" : "no",
            surface.value("eligible", false) ? "yes" : "no"
        );
      }
    }

    void printDwellClickState(const nlohmann::json& ok) {
      std::println(
          "dwell click: {} (mode: {}, default: {}, locked: {}, dragging: {})",
          ok.value("enabled", false) ? "enabled" : "disabled", ok.value("mode", ""), ok.value("default_mode", ""),
          ok.value("mode_locked", false) ? "yes" : "no", ok.value("dragging", false) ? "yes" : "no"
      );
    }

    void printJson(const nlohmann::json& ok) { std::println("{}", ok.dump(2)); }

    struct Printer {
      IpcCommand command;
      IpcReplyPrinter print;
    };
    constexpr Printer kPrinters[] = {
        {IpcCommand::GlobalShortcuts, &printGlobalShortcuts},
        {IpcCommand::OutputCreate, &printOutputName},
        {IpcCommand::ConfigGet, &printConfigValue},
        {IpcCommand::ConfigDump, &printJson},
        {IpcCommand::Effects, &printEffects},
        {IpcCommand::Windows, &printWindows},
        {IpcCommand::FocusedWindow, &printWindowRow},
        {IpcCommand::Workspaces, &printWorkspaces},
        {IpcCommand::Submap, &printSubmap},
        {IpcCommand::Layers, &printLayers},
        {IpcCommand::Outputs, &printOutputs},
        {IpcCommand::Color, &printColor},
        {IpcCommand::Tearing, &printTearing},
        {IpcCommand::KeyboardLayouts, &printKeyboardLayouts},
        {IpcCommand::DwellClickState, &printDwellClickState},
    };
  } // namespace

  IpcReplyPrinter ipcReplyPrinter(IpcCommand command) {
    const auto* it = std::ranges::find(kPrinters, command, &Printer::command);
    return it != std::end(kPrinters) ? it->print : nullptr;
  }

} // namespace umbriel
