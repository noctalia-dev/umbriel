#include "server/ipc/frame_waits.h"

#include "output/output.h"
#include "output/output_topology.h"
#include "server/ipc/connection.h"
#include "server/ipc/reply.h"
#include "wlr.h"

#include <algorithm>
#include <format>
#include <utility>

namespace umbriel {

  namespace {
    // Long enough for any configured animation to finish; a compositor that never settles still answers.
    constexpr int kTimeoutMs = 30000;
  } // namespace

  IpcFrameWaits::IpcFrameWaits(const OutputTopology& topology, Hooks hooks)
      : m_topology(topology), m_hooks(std::move(hooks)) {}

  bool IpcFrameWaits::done(const Wait& wait) const {
    return wait.outputs.empty() && (wait.execution == IpcExecution::DrawnReply || m_hooks.settled());
  }

  void IpcFrameWaits::begin(IpcConnection& connection, IpcExecution execution, std::string reply) {
    Wait wait{.connection = &connection, .execution = execution, .outputs = {}, .reply = std::move(reply)};
    connection.hold(kTimeoutMs);
    for (const auto& output : m_topology.all()) {
      if (output->wlr()->enabled) {
        wait.outputs.emplace_back(output->wlr()->name);
        // An idle output draws no frame on its own, and the reply waits for one from each.
        wlr_output_schedule_frame(output->wlr());
      }
    }
    if (done(wait)) {
      connection.release(std::move(wait.reply));
      return;
    }
    m_waits.push_back(std::move(wait));
  }

  void IpcFrameWaits::expire(IpcConnection& connection) {
    const auto wait = std::ranges::find(m_waits, &connection, &Wait::connection);
    if (wait == m_waits.end()) {
      return;
    }
    const char* what = wait->execution == IpcExecution::SettledReply ? "not settled" : "no frame drawn";
    m_waits.erase(wait);
    connection.release(ipcError(std::format("{} within {}s", what, kTimeoutMs / 1000)).dump());
  }

  void IpcFrameWaits::forget(const IpcConnection& connection) {
    std::erase_if(m_waits, [&](const Wait& wait) { return wait.connection == &connection; });
  }

  void IpcFrameWaits::outputDrew(const Output& output) {
    std::erase_if(m_waits, [&](Wait& wait) {
      // Outputs destroyed during the wait never draw again.
      std::erase_if(wait.outputs, [&](const std::string& name) {
        return name == output.wlr()->name || std::ranges::none_of(m_topology.all(), [&name](const auto& candidate) {
                 return candidate->wlr()->enabled && name == candidate->wlr()->name;
               });
      });
      if (wait.execution == IpcExecution::SettledReply && m_hooks.stalled()) {
        wait.connection->release(
            ipcError("an animation is running on the frozen animation clock; clock-advance past it first").dump()
        );
        return true;
      }
      if (!done(wait)) {
        return false;
      }
      wait.connection->release(std::move(wait.reply));
      return true;
    });
  }

  void IpcFrameWaits::windowCommitted() {
    if (!std::ranges::contains(m_waits, IpcExecution::SettledReply, &Wait::execution)) {
      return;
    }
    for (const auto& output : m_topology.all()) {
      if (output->wlr()->enabled) {
        wlr_output_schedule_frame(output->wlr());
      }
    }
  }

} // namespace umbriel
