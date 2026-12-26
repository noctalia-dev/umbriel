#include "scene/text_buffer.h"

#include "check.h"

#include <format>
#include <string>

namespace {

  int textHeight(const std::string& markup, double scale) {
    return umbriel::measureTextBuffer({.markup = markup, .font = "monospace 11", .padding = 0, .scale = scale})
        .logicalHeight;
  }

} // namespace

// The cheatsheet picks its columns from the heights of separately measured groups.
UMBRIEL_TEST(stackedTextIsAsTallAsItsParts) {
  const std::string heading = "<span weight='bold'>Focus</span>";
  const std::string rows = "<span background='#222222'> Mod+\xe2\x86\x93 </span>  window-focus-down\n\xf0\x9f\x8e\x89";
  for (const double scale : {1.0, 2.0, 3.0}) {
    CHECK_EQ(
        textHeight(std::format("{}\n\n{}", heading, rows), scale),
        textHeight(heading, scale) + textHeight("", scale) + textHeight(rows, scale)
    );
  }
}

int main() { return RUN_TESTS(); }
