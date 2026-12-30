#pragma once

#include "scene/shortcut_approval.h"
#include "scene/surface_shadow.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

struct wlr_box;
struct wlr_output;
struct wlr_scene_tree;

namespace umbriel {
  class DesktopOutputs;

  // Modal confirmation panel, centered on the preferred output. It draws what it is given; whoever shows it interprets
  // the answer.
  class QuitConfirm {
  public:
    struct Question {
      std::string heading;
      std::string detail;
      // Confirming loses something, so the panel uses the error color instead of the warning one.
      bool destructive = false;
    };

    QuitConfirm(const DesktopOutputs& outputs, wlr_scene_tree* parent);
    ~QuitConfirm(); // calls hide()

    QuitConfirm(const QuitConfirm&) = delete;
    QuitConfirm& operator=(const QuitConfirm&) = delete;

    void show(Question question);
    // A review of global shortcuts, on as many pages as the output needs.
    void
    showShortcuts(std::string_view application, std::span<const GlobalShortcutRegistration> shortcuts, bool editing);
    // Lays the review out again if the output changed under it. Returns whether it did, back on the first page.
    bool refreshShortcuts();
    void advanceShortcutPage();
    bool shortcutPageFinal() const;
    size_t shortcutPage() const;
    // 0 while no review is shown.
    size_t shortcutPages() const;
    void hide();
    bool visible() const { return m_tree != nullptr; }
    // Re-renders if visible (output add/remove/scale change). Returns true when the dialog no longer fits anywhere and
    // disappeared.
    bool relayout();
#ifdef UMBRIEL_HARNESS
    // Draws nothing while set, as when no buffer can be allocated.
    void setFailForTest(bool fail) { m_failForTest = fail; }
#endif

  private:
    struct ShortcutReview {
      std::string application;
      std::vector<GlobalShortcutRegistration> shortcuts;
      bool editing = false;
      std::optional<ShortcutApprovalLayout> layout;
      size_t page = 0;
      // What the layout was made for.
      wlr_output* output = nullptr;
      std::array<int, 4> area{};
      double scale = 1.0;
    };

    void render();
    void renderQuestion(const Question& question);
    void renderReview(ShortcutReview& review);
    bool updateLayout(ShortcutReview& review) const;
    void renderPanel(TextBufferResult rendered, const wlr_box& outputBox, bool haveOutput, bool destructive);
    void destroyPanel();

    const DesktopOutputs& m_outputs;
    wlr_scene_tree* m_parent;
    wlr_scene_tree* m_tree = nullptr;
    std::variant<Question, ShortcutReview> m_content;
    SurfaceShadow m_shadow;
#ifdef UMBRIEL_HARNESS
    bool m_failForTest = false;
#endif
  };

} // namespace umbriel
