#include "lock/locked_hint.h"

#include "unit/check.h"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <systemd/sd-bus.h>
#include <wayland-server-core.h>

namespace {
  constexpr auto kSession = "test-session";
  constexpr auto kPath = "/org/freedesktop/login1/session/test";
  using Message = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;

  Message nextCall(wl_event_loop* loop, sd_bus* bus, const char* path, const char* interface, const char* method) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
      sd_bus_message* raw = nullptr;
      const int result = sd_bus_process(bus, &raw);
      Message message(raw, sd_bus_message_unref);
      if (result < 0) {
        break;
      }
      if (message != nullptr && sd_bus_message_is_method_call(message.get(), nullptr, nullptr) > 0) {
        CHECK(sd_bus_message_is_method_call(message.get(), interface, method) > 0);
        CHECK_EQ(std::string_view(sd_bus_message_get_path(message.get())), path);
        return message;
      }
      if (result == 0 && wl_event_loop_dispatch(loop, 10) < 0) {
        break;
      }
    }
    std::println(stderr, "missing call to {}", method);
    std::exit(1);
  }

  Message getSession(wl_event_loop* loop, sd_bus* bus) {
    auto call = nextCall(loop, bus, "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "GetSession");
    const char* id = nullptr;
    CHECK(sd_bus_message_read(call.get(), "s", &id) > 0);
    CHECK(id != nullptr && std::string_view(id) == kSession);
    return call;
  }

  Message expectHint(wl_event_loop* loop, sd_bus* bus, bool expected) {
    auto call = nextCall(loop, bus, kPath, "org.freedesktop.login1.Session", "SetLockedHint");
    int locked = -1;
    CHECK(sd_bus_message_read(call.get(), "b", &locked) > 0);
    CHECK_EQ(locked, static_cast<int>(expected));
    return call;
  }
} // namespace

UMBRIEL_TEST(lockedHintTracksTheLatestStateAcrossDelayedReplies) {
  const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (address == nullptr || *address == '\0' || setenv("DBUS_SYSTEM_BUS_ADDRESS", address, 1) != 0) {
    std::exit(1);
  }
  sd_bus* raw = nullptr;
  if (sd_bus_open_user(&raw) < 0 || sd_bus_request_name(raw, "org.freedesktop.login1", 0) < 0) {
    std::exit(1);
  }
  const std::unique_ptr<sd_bus, decltype(&sd_bus_close_unref)> bus(raw, sd_bus_close_unref);
  const std::unique_ptr<wl_event_loop, decltype(&wl_event_loop_destroy)> loop(
      wl_event_loop_create(), wl_event_loop_destroy
  );
  setenv("XDG_SESSION_ID", kSession, 1);
  umbriel::LockedHint hint(loop.get());
  unsetenv("XDG_SESSION_ID");
  CHECK(hint.active());
  CHECK(!umbriel::LockedHint(loop.get()).active());
  auto startup = getSession(loop.get(), bus.get());
  CHECK(sd_bus_reply_method_return(startup.get(), "o", kPath) >= 0);
  auto initial = expectHint(loop.get(), bus.get(), false);
  CHECK(sd_bus_reply_method_errorf(initial.get(), SD_BUS_ERROR_FAILED, "logind starting") >= 0);

  CHECK(hint.active());
  // Recover the startup clear even if the user never locks the session.
  auto recovery = getSession(loop.get(), bus.get());
  CHECK(sd_bus_reply_method_return(recovery.get(), "o", kPath) >= 0);
  auto cleared = expectHint(loop.get(), bus.get(), false);
  CHECK(sd_bus_reply_method_return(cleared.get(), "") >= 0);

  hint.setLocked(true);
  auto lock = getSession(loop.get(), bus.get());
  CHECK(sd_bus_reply_method_return(lock.get(), "o", kPath) >= 0);
  auto locked = expectHint(loop.get(), bus.get(), true);
  hint.setLocked(true);
  hint.setLocked(false);
  CHECK(sd_bus_reply_method_return(locked.get(), "") >= 0);
  auto unlock = getSession(loop.get(), bus.get());
  CHECK(sd_bus_reply_method_return(unlock.get(), "o", kPath) >= 0);
  auto unlocked = expectHint(loop.get(), bus.get(), false);
  CHECK(sd_bus_reply_method_errorf(unlocked.get(), SD_BUS_ERROR_FAILED, "test failure") >= 0);

  // An unlock during session lookup supersedes a lock that has yet to reach logind.
  hint.setLocked(true);
  auto delayed = getSession(loop.get(), bus.get());
  hint.setLocked(false);
  CHECK(sd_bus_reply_method_return(delayed.get(), "o", kPath) >= 0);
  auto latest = expectHint(loop.get(), bus.get(), false);
  CHECK(sd_bus_reply_method_return(latest.get(), "") >= 0);
  hint.setLocked(true);
  auto retry = getSession(loop.get(), bus.get());
  CHECK(sd_bus_reply_method_return(retry.get(), "o", kPath) >= 0);
  expectHint(loop.get(), bus.get(), true);
}

int main() { return RUN_TESTS(); }
