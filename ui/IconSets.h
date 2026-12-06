#pragma once
#include <string>
#include <vector>

struct ImFontAtlas;
struct ImFontConfig;

namespace david::icons {

// David's own icon sets, drawn over Font Awesome glyphs: assets/icons/<set>/<codepoint>-<name>.svg.
// "classic" keeps Font Awesome as it is.
struct IconSet {
  std::string id;
  const char* label;  // shown in the settings (translated there)
};
const std::vector<IconSet>& iconSets();

// Adds the set's icons as a font source merged before Font Awesome, so their codepoints show the set's
// drawing; `config` gives the merge settings (size, offset, advance) Font Awesome uses. Nothing for "classic".
void addIconSet(ImFontAtlas* atlas, const std::string& id, const ImFontConfig& config);

}
