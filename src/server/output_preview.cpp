#include "server/output_preview.h"

#include "config/overrides.h"
#include "config/store.h"
#include "core/log.h"
#include "core/output_identity.h"
#include "output/output.h"
#include "server/output_topology.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <ranges>
#include <utility>
#include <wayland-server-core.h>

namespace umbriel {
  namespace {
    constexpr Logger kLog("output-preview");
    constexpr int kTimeoutMs = 15000;
    constexpr auto kRestoreFailed = "failed to restore the previous output layout";
    using Clock = std::chrono::steady_clock;
    using Json = nlohmann::json;

    bool displayKey(const OutputTopology& topology, std::span<const std::string> key) {
      static constexpr std::string_view fields[] = {
          "enabled", "mode",           "position",         "scale",         "transform",         "vrr",
          "hdr",     "sdr_white",      "sdr_transfer",     "color_profile", "sdr_gamut",         "bit_depth",
          "tearing", "direct_scanout", "focus_at_startup", "screen_effect", "screen_cast_effect"
      };
      return key.size() == 3
          && key.front() == "output"
          && std::ranges::contains(fields, key.back())
          && std::ranges::any_of(topology.all(), [&](const auto& output) {
               return outputNameMatch(output->identity(), key[1]) != OutputNameMatch::None;
             });
    }
  } // namespace

  struct OutputPreview::Pending {
    uint64_t id = 0;
    toml::table overrides;
    wl_event_source* timer = nullptr;
    Clock::time_point deadline;

    ~Pending() {
      if (timer != nullptr) {
        wl_event_source_remove(timer);
      }
    }
  };

  OutputPreview::OutputPreview(const OutputTopology& topology, wl_event_loop* loop, Hooks hooks)
      : m_topology(topology), m_loop(loop), m_hooks(std::move(hooks)) {}
  OutputPreview::~OutputPreview() = default;

  uint64_t OutputPreview::activeId() const { return active() ? m_pending->id : 0; }

  Json OutputPreview::start(const Json& request) {
    if (active()) {
      return {{"err", "an output preview is already active"}};
    }
    auto& store = configStore();
    if (store.overrides().contains("output")) {
      return {{"err", "clear runtime output overrides before previewing"}};
    }
    auto next = configoverrides::batch(store.persistedOverrides(), request, [this](auto key) {
      return displayKey(m_topology, key);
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
    pending->timer = wl_event_loop_add_timer(m_loop, onTimeout, this);
    if (!pending->timer) {
      return {{"err", "cannot create an output preview timer"}};
    }
    m_pending = std::move(pending);
    bool visible = false;
    for (const auto& output : m_topology.all()) {
      output->stagePreview(candidate);
      if (output->configuredEnabled() && !output->dpmsOff()) {
        visible = true;
      }
    }
    if (!visible) {
      clear();
      return {{"err", "at least one display must remain on"}};
    }
    if (!m_hooks.apply() || std::ranges::none_of(m_topology.all(), [](const auto& output) {
          return output->desktopEnabled() && output->wlr()->enabled;
        })) {
      return {{"err", cancel() ? "failed to apply the output preview" : kRestoreFailed}};
    }
    m_pending->deadline = Clock::now() + std::chrono::milliseconds(kTimeoutMs);
    if (wl_event_source_timer_update(m_pending->timer, kTimeoutMs) < 0) {
      return {{"err", cancel() ? "cannot start the output preview timer" : kRestoreFailed}};
    }
    m_pending->id = ++m_nextId;
    return {{"ok", {{"id", m_pending->id}, {"timeout_ms", kTimeoutMs}}}};
  }

  Json OutputPreview::finish(const Json& request, bool confirm) {
    const auto field = request.find("id");
    const auto id = field != request.end() && field->is_number_unsigned() ? field->get<uint64_t>() : 0;
    if (id != 0 && id == m_failedRestoreId) {
      return {{"err", kRestoreFailed}};
    }
    if (id == 0 || id != activeId()) {
      return {{"err", "unknown output preview"}};
    }
    if (!confirm) {
      return cancel() ? Json{{"ok", nullptr}} : Json{{"err", kRestoreFailed}};
    }
    // A confirm request and the timer can be ready on the same event loop dispatch.
    if (Clock::now() >= m_pending->deadline) {
      return {{"err", cancel() ? "output preview expired" : kRestoreFailed}};
    }
    std::string error;
    const auto result = configStore().confirmOutputs(std::move(m_pending->overrides), error);
    if (!result.success) {
      return {{"err", cancel() ? error : kRestoreFailed}};
    }
    clear();
    m_hooks.accept(result);
    return {{"ok", nullptr}};
  }

  void OutputPreview::clear() {
    for (const auto& output : m_topology.all()) {
      output->finishPreview();
    }
    m_pending.reset();
  }

  bool OutputPreview::cancel() {
    if (!active()) {
      return true;
    }
    for (const auto& output : m_topology.all()) {
      output->stageRollback();
    }
    const bool restored = m_hooks.apply();
    if (!restored) {
      // The timer can run before the client asks to revert. Preserve a failed
      // rollback for that ID without holding the next preview open.
      if (m_pending->id != 0) {
        m_failedRestoreId = m_pending->id;
      }
      kLog.error("failed to restore the previous display configuration");
    }
    clear();
    return restored;
  }

  int OutputPreview::onTimeout(void* data) {
    static_cast<OutputPreview*>(data)->cancel();
    return 0;
  }
} // namespace umbriel
