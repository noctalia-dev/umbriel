#pragma once

namespace umbriel {
  // The child process that reads frames back, composes and encodes them. Serves jobs from its standard input until the
  // compositor closes it, and returns the exit status.
  int runScreenshotWorker();
} // namespace umbriel
