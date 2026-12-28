#include "server/output_preview.h"

#include "config/overrides.h"
#include "config/store.h"
#include "core/log.h"
#include "output/identity.h"
#include "output/output.h"
#include "server/server.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <ranges>
#include <wayland-server-core.h>

namespace umbriel {
  namespace {
    constexpr Logger kLog("output-preview");
    constexpr int kTimeoutMs = 15000;
    using Clock = std::chrono::steady_clock;
    using Json = nlohmann::json;

    bool displayKey(const Server& server, std::span<const std::string> key) {
      static constexpr std::string_view fields[] = {
          "enabled",
          "mode",
          "position",
          "scale",
          "transform",
          "vrr",
          "hdr",
          "sdr_white",
          "sdr_transfer",
          "color_profile",
          "sdr_gamut",
          "bit_depth",
          "color_format",
          "tearing",
          "direct_scanout",
          "focus_at_startup",
          "screen_effect",
          "screen_cast_effect"
      };
      return key.size() == 3
          && key.front() == "output"
          && std::ranges::contains(fields, key.back())
          && std::ranges::any_of(server.outputs(), [&](const auto& output) {
               return outputNameMatch(output->identity(), key[1]) != OutputNameMatch::None;
             });
    }
  } // namespace

  struct OutputPreview::Pending {
    toml::table overrides;
    wl_event_source* timer = nullptr;
    Clock::time_point deadline;

    ~Pending() {
      if (timer != nullptr) {
        wl_event_source_remove(timer);
      }
    }
  };

  OutputPreview::OutputPreview(Server& server) : m_server(server) {}
  OutputPreview::~OutputPreview() = default;

  Json OutputPreview::start(const Json& request) {
    if (active()) {
      return {{"err", "an output preview is already active"}};
    }
    auto& store = configStore();
    if (store.overrides().contains("output")) {
      return {{"err", "clear runtime output overrides before previewing"}};
    }
    auto next = configoverrides::batch(store.persistedOverrides(), request, [this](auto key) {
      return displayKey(m_server, key);
    });
    if (!next) {
      return {{"err", next.error()}};
    }
    if (*next == store.persistedOverrides()) {
      return {{"err", "no output changes to preview"}};
    }
    Config candidate;
    std::string error;
    if (!store.previewOutputs(*next, candidate, error)) {
      return {{"err", error}};
    }
    auto pending = std::make_unique<Pending>();
    pending->overrides = std::move(*next);
    pending->timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_server.display()), onTimeout, this);
    if (!pending->timer) {
      return {{"err", "cannot create an output preview timer"}};
    }
    m_pending = std::move(pending);
    bool visible = false;
    for (const auto& output : m_server.outputs()) {
      output->stagePreview(candidate);
      if (output->configuredEnabled() && !output->dpmsOff()) {
        visible = true;
      }
    }
    if (!visible) {
      clear();
      return {{"err", "at least one display must remain on"}};
    }
    if (!m_server.applyOutputPreview() || std::ranges::none_of(m_server.outputs(), [](const auto& output) {
          return output->desktopEnabled() && output->wlr()->enabled;
        })) {
      cancel();
      return {{"err", "failed to apply the output preview"}};
    }
    m_pending->deadline = Clock::now() + std::chrono::milliseconds(kTimeoutMs);
    if (wl_event_source_timer_update(m_pending->timer, kTimeoutMs) < 0) {
      cancel();
      return {{"err", "cannot start the output preview timer"}};
    }
    return {{"ok", {{"id", ++m_nextId}, {"timeout_ms", kTimeoutMs}}}};
  }

  Json OutputPreview::finish(const Json& request, bool confirm) {
    const auto id = request.find("id");
    if (!active() || id == request.end() || !id->is_number_unsigned() || *id != m_nextId) {
      return {{"err", "unknown output preview"}};
    }
    if (!confirm) {
      return cancel() ? Json{{"ok", nullptr}} : Json{{"err", "failed to restore the previous output layout"}};
    }
    // A confirm request and the timer can be ready on the same event loop dispatch.
    if (Clock::now() >= m_pending->deadline) {
      cancel();
      return {{"err", "output preview expired"}};
    }
    std::string error;
    const auto result = configStore().confirmOutputs(std::move(m_pending->overrides), error);
    if (!result.success) {
      cancel();
      return {{"err", error}};
    }
    clear();
    m_server.acceptOutputPreview(result);
    return {{"ok", nullptr}};
  }

  void OutputPreview::clear() {
    for (const auto& output : m_server.outputs()) {
      output->finishPreview();
    }
    m_pending.reset();
  }

  bool OutputPreview::cancel() {
    if (!active()) {
      return true;
    }
    for (const auto& output : m_server.outputs()) {
      output->stageRollback();
    }
    const bool restored = m_server.applyOutputPreview();
    clear();
    if (!restored) {
      kLog.error("failed to restore the previous display configuration");
    }
    return restored;
  }

  int OutputPreview::onTimeout(void* data) {
    static_cast<OutputPreview*>(data)->cancel();
    return 0;
  }
} // namespace umbriel
