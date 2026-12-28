#include "core/scheduling.h"

#include "core/log.h"

#include <cstring>
#include <pthread.h>
#include <sched.h>

namespace {
  constexpr Logger kLog("scheduling");
} // namespace

void requestRealtimeScheduling() {
  sched_param param{};
  param.sched_priority = sched_get_priority_min(SCHED_RR);

  // Needs CAP_SYS_NICE or a non-zero RLIMIT_RTPRIO; without either the thread keeps its current policy.
  const int result = pthread_setschedparam(pthread_self(), SCHED_RR | SCHED_RESET_ON_FORK, &param);
  if (result != 0) {
    kLog.debug("real-time scheduling unavailable: {}", std::strerror(result));
    return;
  }

  kLog.info("using SCHED_RR priority {}", param.sched_priority);
}
