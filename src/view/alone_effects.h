#pragma once

#include "config/resolve_rules.h"

#include <cstdint>
#include <optional>

namespace umbriel {

  class View;

  // The size effects `match.is_alone` rules give a window while it is alone in the layout. One of them applies at a
  // time, and the window remembers which one to undo once it is not alone anymore.
  class AloneEffects {
  public:
    // What the opening configure seeded from an alone-only rule, so map can hand that state to the alone effect and
    // drop it if the window does not end up alone (or, for the two output-covering states, sole in its column).
    enum class Seed : uint8_t {
      None,
      Fullscreen,
      MaximizeToEdges,
      Maximize,
    };

    explicit AloneEffects(View& view);

    AloneEffects(const AloneEffects&) = delete;
    AloneEffects& operator=(const AloneEffects&) = delete;

    // In the workspace's only tiled column, whatever the number of windows that column holds.
    bool inLayout() const;
    // True when nothing else occupies the workspace, a float counting as much as a tile.
    bool onlyWindow() const;
    // Whether the maximize on screen is this effect's rather than the user's or the client's.
    bool ownsMaximize() const;
    // Applies or undoes the alone size effect after the workspace's tiled set changes.
    bool stateChanged();
    // Releases a maximize or scrolling extent this window owns on a shared column before it leaves the layout.
    void releaseColumnWide();
    void seedOpening(Seed seed) { m_openingSeed = seed; }
    // Hands the state the opening configure seeded from the alone rules to the alone effect, or drops it when the
    // window did not open alone after all.
    void settleOpening();
    // Adopts a named scrolling column that only the alone rules select, before the opening attach looks for it.
    void registerOpeningColumn();
    // Forgets the effect without undoing it.
    void reset();

  private:
    enum class Action {
      None,
      Fullscreen,
      MaximizeToEdges,
      Maximize,
      Width,
    };

    static ResolvedWindowRule diff(const ResolvedWindowRule& alone, const ResolvedWindowRule& other);
    bool applyDelta(const ResolvedWindowRule& delta);
    void revert();

    View& m_view;

    bool m_active = false;
    Action m_action = Action::None;
    ResolvedWindowRule m_lastDelta;
    std::optional<double> m_savedWidthFrac;
    Seed m_openingSeed = Seed::None;
  };

} // namespace umbriel
