#pragma once

// The event loop presents frames and moves the cursor, so it must not wait behind a CPU-saturating workload. Ask for
// round-robin real-time scheduling at the lowest priority. SCHED_RESET_ON_FORK returns every child process and thread
// created afterwards to normal scheduling.

void requestRealtimeScheduling();
