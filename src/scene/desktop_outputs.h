#pragma once

#include <span>
#include <string_view>
#include <vector>

struct wlr_box;
struct wlr_cursor;
struct wlr_output;
struct wlr_output_layout;
struct wlr_scene_output_layout;

namespace umbriel {

  class DesktopOutput;

  // Every output, in the order they appeared, and where they sit in the layout. OutputTopology owns the outputs and
  // decides which of them are on the desktop.
  class DesktopOutputs {
  public:
    DesktopOutputs() = default;
    DesktopOutputs(const DesktopOutputs&) = delete;
    DesktopOutputs& operator=(const DesktopOutputs&) = delete;

    void setLayout(wlr_output_layout* layout) { m_layout = layout; }
    // The scene that follows the layout.
    void setSceneLayout(wlr_scene_output_layout* layout) { m_sceneLayout = layout; }
    // The pointer whose position selects the preferred output. Null during startup and teardown.
    void setPointer(const wlr_cursor* pointer) { m_pointer = pointer; }

    wlr_output_layout* layout() const { return m_layout; }
    wlr_scene_output_layout* sceneLayout() const { return m_sceneLayout; }
    const wlr_cursor* pointer() const { return m_pointer; }
    std::span<DesktopOutput* const> all() const { return m_outputs; }
    // The output under the pointer, else the first enabled one.
    DesktopOutput* preferred() const;
    wlr_output* preferredWlr() const;
    DesktopOutput* at(double lx, double ly) const;
    // The enabled output with this connector or descriptor. Disabled outputs are off the desktop: rules and keybinds
    // must not be able to address them, or windows and focus would land on a blank screen.
    DesktopOutput* named(std::string_view name) const;
    wlr_box usableAreaAt(double lx, double ly) const;
    // Keyboard focus or a dynamic window rule changed, which every output's color and refresh policy reads.
    void presentationChanged() const;

    // An output enrolls itself for as long as it exists.
    void add(DesktopOutput& output) { m_outputs.push_back(&output); }
    void remove(const DesktopOutput& output) { std::erase(m_outputs, &output); }

  private:
    wlr_output_layout* m_layout = nullptr;
    wlr_scene_output_layout* m_sceneLayout = nullptr;
    const wlr_cursor* m_pointer = nullptr;
    std::vector<DesktopOutput*> m_outputs;
  };

} // namespace umbriel
