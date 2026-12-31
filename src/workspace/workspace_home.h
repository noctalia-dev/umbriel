#pragma once

#include "core/output_identity.h"
#include "workspace/displaced_workspace.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace umbriel {

  // Where a workspace belongs while it lives somewhere else, and whose privacy rules it keeps meanwhile.
  class WorkspaceHome {
  public:
    // Outlives the output it names.
    struct OwnedIdentity {
      explicit OwnedIdentity(const OutputIdentity& identity);
      OutputIdentity view() const { return {.connector = connector, .make = make, .model = model, .serial = serial}; }

      std::string connector;
      std::string make;
      std::string model;
      std::string serial;
    };

    // The output a whole workspace was moved off when it went away.
    const std::optional<OwnedIdentity>& displacedFrom() const { return m_displacedFrom; }
    void setDisplacedFrom(const OutputIdentity& identity) { m_displacedFrom.emplace(identity); }
    void clearDisplacedFrom() { m_displacedFrom.reset(); }

    // The absent workspace this one is a temporary refuge for, or null.
    const std::shared_ptr<const DisplacedWorkspace>& origin() const { return m_origin; }
    void setOrigin(std::shared_ptr<const DisplacedWorkspace> origin) { m_origin = std::move(origin); }

    // Positional privacy stays tied to `output` and `index` while the workspace is away from them.
    void rememberPosition(const OutputIdentity& output, size_t index);
    // It joined another output, where it stays unless it is only displaced.
    void settle();
    // Whether capture is blocked for the workspace, at `index` of `output` now, or on none.
    bool captureBlocked(
        std::optional<std::string_view> name, size_t index, const std::optional<OutputIdentity>& output
    ) const;

  private:
    std::optional<OwnedIdentity> m_displacedFrom;
    std::shared_ptr<const DisplacedWorkspace> m_origin;
    std::optional<OwnedIdentity> m_rememberedOutput;
    size_t m_rememberedIndex = 0;
  };

} // namespace umbriel
