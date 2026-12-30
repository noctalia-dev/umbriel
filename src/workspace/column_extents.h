#pragma once

#include <optional>
#include <vector>

namespace umbriel {

  class View;
  class Workspace;

  // The extents of a workspace's scrolling columns: what rules and saved state set them to, and which window's rule
  // speaks for a named column. An extent is given in pixels or as a fraction, pixels first.
  class ColumnExtents {
  public:
    explicit ColumnExtents(Workspace& workspace) : m_workspace(workspace) {}

    ColumnExtents(const ColumnExtents&) = delete;
    ColumnExtents& operator=(const ColumnExtents&) = delete;

    // The width fraction of `view`'s scrolling column, or nullopt when it is not in one.
    std::optional<double> fraction(const View& view) const;
    // The width fraction a new scrolling column gets. Only meaningful on a scrolling workspace.
    double defaultFraction() const;
    // Applies a window rule's extent to `view`'s scrolling column and arranges at the next frame. Does nothing when the
    // view has no scrolling column.
    void set(View& view, std::optional<int> px, std::optional<double> fraction, bool animate);
    // Gives the scrolling column `view` just created back the extent it had before it floated; joining a named column
    // keeps that column's established extent. Returns whether `view` has a scrolling column, which consumes the saved
    // extent either way.
    bool restore(View& view, std::optional<int> px, std::optional<double> fraction);
    // Without arranging.
    void apply(int column, std::optional<int> px, std::optional<double> fraction);

    // Whether `view` founded its named column here.
    bool owns(const View* view) const;
    void setOwns(View* view, bool owns);
    // Whether a rule or saved extent of `view` applies to its column.
    bool speaksFor(const View* view) const;
    void forget(const View* view) { std::erase(m_owners, view); }

    // Around a switch to another layout and back: each column's extent stays with its leading view.
    void saveAll();
    void restoreAll();

  private:
    Workspace& m_workspace;
    std::vector<View*> m_owners;
  };

} // namespace umbriel
