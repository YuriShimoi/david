#include "platform/Clipboard.h"
#ifdef _WIN32
#include <SDL3/SDL.h>
#include <windows.h>
#include <cstring>
#endif

namespace david::platform {

#ifdef _WIN32
#pragma region [ Windows ]
static const wchar_t* SVG_FORMAT = L"image/svg+xml";

// Copies bytes into a movable global block, the kind SetClipboardData takes
static HGLOBAL globalCopy(const void* data, size_t size) {
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
  if(!mem) return nullptr;
  void* dst = GlobalLock(mem);
  if(!dst) {
    GlobalFree(mem);
    return nullptr;
  }
  std::memcpy(dst, data, size);
  GlobalUnlock(mem);
  return mem;
}

// The clipboard keeps the block when this works; otherwise it is freed here
static bool setFormat(UINT format, HGLOBAL mem) {
  if(!mem) return false;
  if(SetClipboardData(format, mem)) return true;
  GlobalFree(mem);
  return false;
}

// A bottom-up 32-bit DIB with premultiplied BGRA: the Windows convention, so programs that read alpha (browsers,
// Office) keep the transparency and the rest see black there
static std::vector<uint8_t> dibBytes(int width, int height, const uint32_t* pixels) {
  BITMAPINFOHEADER head{};
  head.biSize = sizeof head;
  head.biWidth = width;
  head.biHeight = height;
  head.biPlanes = 1;
  head.biBitCount = 32;
  head.biCompression = BI_RGB;
  head.biSizeImage = DWORD(width) * height * 4;
  std::vector<uint8_t> out(sizeof head + head.biSizeImage);
  std::memcpy(out.data(), &head, sizeof head);
  uint8_t* dst = out.data() + sizeof head;
  for(int y = height - 1; y >= 0; y--) {
    const uint32_t* row = pixels + size_t(y) * width;
    for(int x = 0; x < width; x++) {
      uint32_t p = row[x];
      uint32_t r = p & 0xFF;
      uint32_t g = (p >> 8) & 0xFF;
      uint32_t b = (p >> 16) & 0xFF;
      uint32_t a = p >> 24;
      dst[0] = uint8_t((b * a + 127) / 255);
      dst[1] = uint8_t((g * a + 127) / 255);
      dst[2] = uint8_t((r * a + 127) / 255);
      dst[3] = uint8_t(a);
      dst += 4;
    }
  }
  return out;
}

static HWND windowHandle(void* window) {
  SDL_PropertiesID props = SDL_GetWindowProperties(static_cast<SDL_Window*>(window));
  return static_cast<HWND>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
}

// The clipboard can be held by another program for a moment
static bool openClipboard(HWND owner) {
  const int ATTEMPTS = 5;
  for(int i = 0; i < ATTEMPTS; i++) {
    if(OpenClipboard(owner)) return true;
    Sleep(10);
  }
  return false;
}

bool putImage(void* window, const std::vector<uint8_t>& png, int width, int height, const uint32_t* pixels,
              const std::string& svg) {
  HWND owner = windowHandle(window);
  if(!owner || !openClipboard(owner)) return false;
  EmptyClipboard();
  std::vector<uint8_t> dib = dibBytes(width, height, pixels);
  bool ok = setFormat(CF_DIB, globalCopy(dib.data(), dib.size()));
  UINT pngFormat = RegisterClipboardFormatW(L"PNG");
  ok = setFormat(pngFormat, globalCopy(png.data(), png.size())) && ok;
  if(!svg.empty()) {
    UINT svgFormat = RegisterClipboardFormatW(SVG_FORMAT);
    setFormat(svgFormat, globalCopy(svg.data(), svg.size()));
  }
  CloseClipboard();
  return ok;
}

std::string clipboardSvg() {
  UINT format = RegisterClipboardFormatW(SVG_FORMAT);
  if(!IsClipboardFormatAvailable(format)) return "";
  if(!openClipboard(nullptr)) return "";
  std::string out;
  if(HANDLE mem = GetClipboardData(format)) {
    if(const char* text = static_cast<const char*>(GlobalLock(mem))) {
      size_t size = GlobalSize(mem);
      // Some programs end the text with a zero inside the block
      out.assign(text, strnlen(text, size));
      GlobalUnlock(mem);
    }
  }
  CloseClipboard();
  return out;
}
#pragma endregion
#else
bool putImage(void*, const std::vector<uint8_t>&, int, int, const uint32_t*, const std::string&) {
  return false;
}

std::string clipboardSvg() {
  return "";
}
#endif

}
