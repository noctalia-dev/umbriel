#pragma once

#include "wlr_color.h"

#include <utility>

extern "C" {
#include <wlr/types/wlr_output.h>
}

namespace umbriel {

  enum class [[nodiscard]] RenderedStateCommitResult {
    BuildFailed,
    MissingBuffer,
    CommitFailed,
    Committed,
  };

  // A configured commit must carry a buffer built for its own pending state. Without one wlroots may supply a cleared
  // buffer, and a following nonblocking commit can race the modeset and leave it visible. Pinned by
  // output-hdr-transition.
  template <typename Build, typename Commit>
  RenderedStateCommitResult commitRenderedState(wlr_output_state& state, Build&& build, Commit&& commit) {
    if (!std::forward<Build>(build)(state)) {
      return RenderedStateCommitResult::BuildFailed;
    }
    if ((state.committed & WLR_OUTPUT_STATE_BUFFER) == 0 || state.buffer == nullptr) {
      return RenderedStateCommitResult::MissingBuffer;
    }
    return std::forward<Commit>(commit)(state) ? RenderedStateCommitResult::Committed
                                               : RenderedStateCommitResult::CommitFailed;
  }

} // namespace umbriel
