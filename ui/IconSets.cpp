// David's icon sets: SVG icons drawn by the vector renderer into the font atlas, in place of Font Awesome glyphs.
// They come in through a custom ImGui font loader, so every ICON_FA_* string shows the set's drawing.
#include "ui/IconSets.h"
#include "core/Text.h"
#include "core/io/Png.h"
#include "core/io/Svg.h"
#include "core/Vector.h"
#include "platform/Log.h"
#include "platform/Paths.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

namespace david::icons {

namespace {
namespace fs = std::filesystem;

const char* NAME_PREFIX = "david-icons:";
// Font Awesome's em box: 512 units, 448 above the baseline. The sets' 24-unit grid keeps 1 unit of margin,
// so units 1..23 fill the same box as a Font Awesome glyph.
const float FA_ASCENT = 448.0f / 512.0f;
const float GRID = 24.0f;
const float GRID_MARGIN = 1.0f;

// The files' viewBox: 512 units for the 24-unit grid
const double VIEW = 512.0;

// The tools' icons (U+EA00..) replace glyphs of david-icons.ttf, which App::loadFonts adds at the full font
// size, while Font Awesome (and this set's font) gets 0.9 of it
const ImWchar TOOL_ICONS_FIRST = 0xEA00;
const float TOOL_ICONS_SCALE = 1.0f / 0.9f;

struct SetData {
  std::vector<ImWchar> codepoints;
  std::vector<VecTree> drawings;
};

std::map<std::string, SetData>& loadedSets() {
  static std::map<std::string, SetData> sets;
  return sets;
}

// <codepoint hex>-<name>.svg files of the set's folder: plain paths, the faded faces as fill-opacity
SetData readSet(const std::string& id) {
  SetData set;
  fs::path folder = pathFromUtf8(paths::exeDir() + "assets/icons/" + id);
  std::error_code ec;
  for(auto& entry : fs::directory_iterator(folder, ec)) {
    if(entry.path().extension() != ".svg") continue;
    std::string stem = pathToUtf8(entry.path().stem());
    unsigned long codepoint = std::strtoul(stem.c_str(), nullptr, 16);
    if(codepoint == 0 || codepoint > 0xFFFF) continue;
    std::ifstream in(entry.path(), std::ios::binary);
    std::string text{ std::istreambuf_iterator<char>(in), {} };
    svg::ReadResult read;
    std::string err;
    if(!svg::read(text, read, err)) {
      log::warn("icon " + pathToUtf8(entry.path().filename()) + ": " + err);
      continue;
    }
    VecTree drawing;
    drawing.objects = std::move(read.objects);
    set.codepoints.push_back(ImWchar(codepoint));
    set.drawings.push_back(std::move(drawing));
  }
  log::info("icon set " + id + ": " + std::to_string(set.codepoints.size()) + " icons");
  return set;
}

// Alpha of the icon's 24-unit grid drawn at `scale` pixels per unit into a size x size square
std::vector<unsigned char> rasterize(const VecTree& drawing, int size, float scale) {
  std::vector<uint32_t> pixels;
  double fit = scale * GRID / VIEW;
  renderVector(drawing, Affine::scaling(fit, fit), size, size, pixels);
  std::vector<unsigned char> alpha(pixels.size());
  for(size_t i = 0; i < pixels.size(); i++) alpha[i] = (unsigned char)(pixels[i] >> 24);
  return alpha;
}

bool srcInit(ImFontAtlas*, ImFontConfig* src) {
  std::string id = src->Name + std::strlen(NAME_PREFIX);
  auto& sets = loadedSets();
  if(!sets.count(id)) sets[id] = readSet(id);
  src->FontLoaderData = &sets[id];
  return true;
}

int glyphIndex(ImFontAtlas*, ImFontConfig* src, ImWchar codepoint) {
  auto* set = static_cast<SetData*>(src->FontLoaderData);
  auto it = std::find(set->codepoints.begin(), set->codepoints.end(), codepoint);
  return it == set->codepoints.end() ? 0 : int(it - set->codepoints.begin()) + 1;
}

bool containsGlyph(ImFontAtlas*, ImFontConfig* src, int index) {
  auto* set = static_cast<SetData*>(src->FontLoaderData);
  return index > 0 && index <= int(set->codepoints.size());
}

// Placed like a Font Awesome glyph of the same size: em box from 448/512 above the baseline to 64/512 below
bool loadGlyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void*, int index, ImFontGlyph* glyph,
               float* advanceOnly) {
  auto* set = static_cast<SetData*>(src->FontLoaderData);
  float refSize = baked->OwnerFont->Sources[0]->SizePixels;
  float relative = refSize > 0 ? src->SizePixels / refSize : 1.0f;
  float em = baked->Size * relative;
  if(set->codepoints[size_t(index - 1)] >= TOOL_ICONS_FIRST) em *= TOOL_ICONS_SCALE;
  float unit = em / (GRID - 2 * GRID_MARGIN);
  float advance = GRID * unit;
  if(advanceOnly) {
    *advanceOnly = advance;
    return true;
  }
  glyph->AdvanceX = advance;
  float density = src->RasterizerDensity * baked->RasterizerDensity;
  int size = std::max(1, int(std::ceil(advance * density)));
  float scale = unit * density;
  ImFontAtlasRectId pack = ImFontAtlasPackAddRect(atlas, size, size);
  if(pack == ImFontAtlasRectId_Invalid) return false;
  ImTextureRect* rect = ImFontAtlasPackGetRect(atlas, pack);
  std::vector<unsigned char> alpha = rasterize(set->drawings[size_t(index - 1)], size, scale);
  float offsetScale = refSize > 0 ? baked->Size / refSize : 1.0f;
  float offsetY = std::floor(src->GlyphOffset.y * offsetScale + 0.5f) + std::round(baked->Ascent);
  float top = offsetY - FA_ASCENT * em - GRID_MARGIN * unit;
  glyph->X0 = 0;
  glyph->Y0 = top;
  glyph->X1 = size / density;
  glyph->Y1 = top + size / density;
  glyph->Visible = true;
  glyph->PackId = pack;
  ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, glyph, rect, alpha.data(), ImTextureFormat_Alpha8, size);
  return true;
}

const ImFontLoader* loader() {
  static ImFontLoader l;
  l.Name = "david-icon-sets";
  l.FontSrcInit = srcInit;
  l.FontSrcGetGlyphIndexFromCodepoint = glyphIndex;
  l.FontSrcContainsGlyph = containsGlyph;
  l.FontBakedLoadGlyph = loadGlyph;
  return &l;
}
}

const std::vector<IconSet>& iconSets() {
  static const std::vector<IconSet> sets = {
    { "classic", N_("Classic") },
    { "sober", N_("Sober") },
    { "funky", N_("Funky") },
  };
  return sets;
}

void addIconSet(ImFontAtlas* atlas, const std::string& id, const ImFontConfig& config) {
  bool known = std::any_of(iconSets().begin(), iconSets().end(), [&](const IconSet& s) { return s.id == id; });
  if(!known || id == "classic") return;
  ImFontConfig cfg = config;
  cfg.FontLoader = loader();
  cfg.FontData = nullptr;
  cfg.FontDataSize = 0;
  std::snprintf(cfg.Name, sizeof cfg.Name, "%s%s", NAME_PREFIX, id.c_str());
  atlas->AddFont(&cfg);
}

}
