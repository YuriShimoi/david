#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace david::platform {

// Windows: puts a copied image on the clipboard as PNG, a 32-bit bitmap (the format most programs read) and,
// when given, SVG, all at once. window is the SDL window that owns the clipboard. False where this isn't
// done (Linux: SDL handles the clipboard) or when the clipboard is busy.
bool putImage(void* window, const std::vector<uint8_t>& png, int width, int height, const uint32_t* pixels,
              const std::string& svg);

// Windows: the SVG on the clipboard (from David or an SVG editor), empty when there is none
std::string clipboardSvg();

}
