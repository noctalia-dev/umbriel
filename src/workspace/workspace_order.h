#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace umbriel {

  class Workspace;

  // One output's workspaces, in order.
  using WorkspaceStrip = std::span<const std::unique_ptr<Workspace>>;

  // Where `incoming` joins a strip: a named workspace by its order among the named ones, an anonymous one last, or
  // beside `active` on an output with a fixed count. The empty workspaces a dynamic strip keeps at its ends stay there.
  size_t workspaceInsertIndex(WorkspaceStrip strip, const Workspace& incoming, bool dynamic, const Workspace* active);

  // The label of every workspace in a strip. An anonymous workspace is labelled with its position, which `--index`
  // addresses. Only a named workspace in this same strip moves it to the next free label, so one output never shows a
  // label twice and names on other outputs never relabel this one.
  std::vector<std::string> workspaceLabels(WorkspaceStrip strip);

  // The empty anonymous workspaces a dynamic strip does not prune. The optional leading empty and the trailing empty
  // are distinct entries, including before the first view maps, so a leading empty never doubles as the trailing one.
  struct EmptyKeepers {
    Workspace* front = nullptr;
    Workspace* active = nullptr;
    Workspace* back = nullptr;

    bool keeps(const Workspace* workspace) const {
      return workspace == front || workspace == active || workspace == back;
    }
  };
  EmptyKeepers emptyKeepers(WorkspaceStrip strip, Workspace* active, bool emptyAbove);

  // An unnamed workspace no window of its own is on.
  bool emptyAnonymous(const Workspace& workspace);

} // namespace umbriel
