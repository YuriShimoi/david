// Timelapse recording files and their export to an animated WebP or APNG
#include "core/Timelapse.h"
#include "core/Color.h"
#include "core/io/Anim.h"
#include "core/io/Png.h"
#include "core/io/Video.h"
#include "core/Palette.h"
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace david::timelapse {

namespace {
const char MAGIC[4] = { 'D', 'T', 'L', '1' };
// A step's header: image width and height, rectangle x, y, width, height, compressed byte count
const int HEADER_INTS = 7;
const int MAX_SIDE = 65535;

bool sameRow(const uint32_t* a, const uint32_t* b, int w) {
  return std::memcmp(a, b, size_t(w) * 4) == 0;
}

// The rectangle where two images of the same size differ; false when they don't
bool changedRect(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, int w, int h, Patch& rect) {
  int x0 = w;
  int x1 = -1;
  int y0 = h;
  int y1 = -1;
  for(int y = 0; y < h; y++) {
    const uint32_t* rowA = a.data() + size_t(y) * w;
    const uint32_t* rowB = b.data() + size_t(y) * w;
    if(sameRow(rowA, rowB, w)) continue;
    y0 = std::min(y0, y);
    y1 = y;
    for(int x = 0; x < w; x++) {
      if(rowA[x] == rowB[x]) continue;
      x0 = std::min(x0, x);
      x1 = std::max(x1, x);
    }
  }
  if(y1 < 0) return false;
  rect.x = x0;
  rect.y = y0;
  rect.w = x1 - x0 + 1;
  rect.h = y1 - y0 + 1;
  return true;
}

void copyRect(const uint32_t* from, int fromW, int x, int y, int w, int h, uint32_t* to) {
  for(int row = 0; row < h; row++) {
    const uint32_t* src = from + size_t(y + row) * fromW + x;
    std::memcpy(to + size_t(row) * w, src, size_t(w) * 4);
  }
}

void pasteRect(const uint32_t* from, int x, int y, int w, int h, uint32_t* to, int toW) {
  for(int row = 0; row < h; row++) {
    uint32_t* dst = to + size_t(y + row) * toW + x;
    std::memcpy(dst, from + size_t(row) * w, size_t(w) * 4);
  }
}
}

#pragma region [ Recorder ]
Recorder::~Recorder() {
  if(_thread.joinable()) stop();
}

bool Recorder::start(const std::string& path, std::string& error) {
  _file.open(pathFromUtf8(path), std::ios::binary | std::ios::trunc);
  if(!_file) {
    error = "can't create the recording file";
    return false;
  }
  _file.write(MAGIC, sizeof MAGIC);
  _file.flush();
  _thread = std::thread([this] { run(); });
  return true;
}

bool Recorder::resume(const std::string& path, std::string& error) {
  _file.clear();
  _file.open(pathFromUtf8(path), std::ios::binary | std::ios::app);
  if(!_file) {
    error = "can't open the recording file";
    return false;
  }
  _stopping = false;
  _thread = std::thread([this] { run(); });
  return true;
}

void Recorder::add(std::vector<uint32_t> px, int w, int h) {
  std::unique_lock lock(_mutex);
  _wake.wait(lock, [this] { return !_hasNext; });
  _next = std::move(px);
  _nextW = w;
  _nextH = h;
  _hasNext = true;
  lock.unlock();
  _wake.notify_all();
}

void Recorder::stop() {
  {
    std::lock_guard lock(_mutex);
    _stopping = true;
  }
  _wake.notify_all();
  if(_thread.joinable()) _thread.join();
  _file.close();
}

void Recorder::run() {
  while(true) {
    std::vector<uint32_t> px;
    int w = 0;
    int h = 0;
    {
      std::unique_lock lock(_mutex);
      _wake.wait(lock, [this] { return _hasNext || _stopping; });
      if(!_hasNext) return;
      px = std::move(_next);
      w = _nextW;
      h = _nextH;
      _hasNext = false;
    }
    _wake.notify_all();
    record(px, w, h);
  }
}

void Recorder::record(std::vector<uint32_t>& px, int w, int h) {
  Patch patch;
  patch.imageW = w;
  patch.imageH = h;
  bool sizeChanged = _last.empty() || w != _lastW || h != _lastH;
  if(sizeChanged) {
    patch.w = w;
    patch.h = h;
  } else if(!changedRect(_last, px, w, h, patch)) {
    return;
  }
  patch.px.resize(size_t(patch.w) * patch.h);
  copyRect(px.data(), w, patch.x, patch.y, patch.w, patch.h, patch.px.data());
  write(patch);
  _last = std::move(px);
  _lastW = w;
  _lastH = h;
}

void Recorder::write(const Patch& patch) {
  uLong size = uLong(patch.px.size() * 4);
  uLongf packedSize = compressBound(size);
  std::vector<uint8_t> packed(packedSize);
  const Bytef* raw = reinterpret_cast<const Bytef*>(patch.px.data());
  if(compress2(packed.data(), &packedSize, raw, size, Z_BEST_SPEED) != Z_OK) {
    _failed = true;
    return;
  }
  int32_t header[HEADER_INTS] = { patch.imageW, patch.imageH, patch.x, patch.y, patch.w, patch.h, int32_t(packedSize) };
  _file.write(reinterpret_cast<const char*>(header), sizeof header);
  _file.write(reinterpret_cast<const char*>(packed.data()), std::streamsize(packedSize));
  _file.flush();
  if(!_file) {
    _failed = true;
    return;
  }
  _steps++;
}
#pragma endregion

#pragma region [ Reader ]
bool Reader::open(const std::string& path) {
  _file.open(pathFromUtf8(path), std::ios::binary);
  char magic[4] = {};
  _file.read(magic, sizeof magic);
  return _file && std::memcmp(magic, MAGIC, sizeof magic) == 0;
}

bool Reader::next(Patch& patch) {
  int32_t header[HEADER_INTS] = {};
  _file.read(reinterpret_cast<char*>(header), sizeof header);
  if(!_file) return false;
  patch.imageW = header[0];
  patch.imageH = header[1];
  patch.x = header[2];
  patch.y = header[3];
  patch.w = header[4];
  patch.h = header[5];
  int32_t packedSize = header[6];
  bool imageOk = patch.imageW > 0 && patch.imageH > 0 && patch.imageW <= MAX_SIDE && patch.imageH <= MAX_SIDE;
  bool rectOk = patch.x >= 0 && patch.y >= 0 && patch.w > 0 && patch.h > 0;
  bool inside = patch.x + patch.w <= patch.imageW && patch.y + patch.h <= patch.imageH;
  if(!imageOk || !rectOk || !inside || packedSize <= 0) return false;
  std::vector<uint8_t> packed;
  packed.resize(size_t(packedSize));
  _file.read(reinterpret_cast<char*>(packed.data()), packedSize);
  if(!_file) return false;
  patch.px.resize(size_t(patch.w) * patch.h);
  uLongf size = uLongf(patch.px.size() * 4);
  Bytef* raw = reinterpret_cast<Bytef*>(patch.px.data());
  int result = uncompress(raw, &size, packed.data(), uLong(packedSize));
  return result == Z_OK && size == patch.px.size() * 4;
}
#pragma endregion

#pragma region [ Export ]
const char* extension(EFormat format) {
  if(format == EFormat::Apng) return ".png";
  if(format == EFormat::Gif) return ".gif";
  if(format == EFormat::Mp4) return ".mp4";
  return ".webp";
}

void scaledSize(int w, int h, int percent, int& outW, int& outH) {
  double scale = percent / 100.0;
  outW = std::max(1, int(std::lround(w * scale)));
  outH = std::max(1, int(std::lround(h * scale)));
}

namespace {
const int LOOP_FOREVER = 0;
// GIF palettes are picked from this many pixels at most
const size_t PALETTE_SAMPLES = size_t(4) << 20;

struct Summary {
  int steps = 0;
  int w = 0;
  int h = 0;
  bool resized = false;  // some step has another image size
  size_t pixels = 0;     // pixels in all the steps' rectangles
};

Summary summarize(const std::string& recording) {
  Summary s;
  Reader reader;
  if(!reader.open(recording)) return s;
  Patch patch;
  while(reader.next(patch)) {
    bool otherSize = s.steps > 0 && (patch.imageW != s.w || patch.imageH != s.h);
    if(otherSize) s.resized = true;
    s.steps++;
    s.w = std::max(s.w, patch.imageW);
    s.h = std::max(s.h, patch.imageH);
    s.pixels += patch.px.size();
  }
  return s;
}

// The GIF palette: every opaque color when there are 255 at most, else 255 picked by median cut from a
// sample of the pixels. hasClear: some pixel is transparent.
std::vector<uint32_t> gifColors(const std::string& recording, const Summary& s, bool& hasClear) {
  hasClear = false;
  std::unordered_map<uint32_t, bool> unique;
  std::vector<uint32_t> samples;
  size_t stride = 1 + s.pixels / PALETTE_SAMPLES;
  size_t seen = 0;
  Reader reader;
  reader.open(recording);
  Patch patch;
  while(reader.next(patch)) {
    for(uint32_t c : patch.px) {
      bool clear = (c >> 24) < 128;
      if(clear) {
        hasClear = true;
        continue;
      }
      bool counting = unique.size() <= 255;
      if(counting) unique.emplace(c & 0xFFFFFF, true);
      if(seen % stride == 0) samples.push_back(c | 0xFF000000u);
      seen++;
    }
  }
  std::vector<uint32_t> colors;
  if(unique.size() <= 255) {
    for(auto& entry : unique) colors.push_back(entry.first);
    return colors;
  }
  Palette reduced = Palette::fromPixels(samples, 255);
  for(uint32_t c : reduced.colors) colors.push_back(c & 0xFFFFFF);
  return colors;
}
}

bool exportFile(const std::string& recording, const std::string& out, const ExportOptions& options,
                std::atomic<float>& progress, std::string& error) {
  progress = 0;
  Summary s = summarize(recording);
  if(s.steps == 0) {
    error = "the recording is empty";
    return false;
  }
  bool webp = options.format == EFormat::WebP;
  bool gifOut = options.format == EFormat::Gif;
  bool mp4Out = options.format == EFormat::Mp4;
  int outW = s.w;
  int outH = s.h;
  scaledSize(s.w, s.h, options.scalePercent, outW, outH);
  bool scaled = outW != s.w || outH != s.h;
  bool tooBig = outW > webpanim::MAX_SIDE || outH > webpanim::MAX_SIDE;
  if(webp && tooBig) {
    error = "the animation is too big for WebP (16383 pixels a side at most), pick APNG or a smaller scale";
    return false;
  }
  std::unique_ptr<webpanim::Writer> webpWriter;
  std::unique_ptr<apng::Writer> apngWriter;
  std::unique_ptr<gif::Writer> gifWriter;
  std::unique_ptr<mp4::Writer> mp4Writer;
  bool gifWhole = false;
  if(webp) webpWriter = std::make_unique<webpanim::Writer>(outW, outH, LOOP_FOREVER);
  if(options.format == EFormat::Apng) apngWriter = std::make_unique<apng::Writer>(outW, outH, s.steps, LOOP_FOREVER);
  if(gifOut) {
    bool hasClear = false;
    std::vector<uint32_t> colors = gifColors(recording, s, hasClear);
    // A smaller step leaves transparent pixels around it
    gifWhole = hasClear || s.resized;
    gifWriter = std::make_unique<gif::Writer>(outW, outH, std::move(colors), gifWhole, LOOP_FOREVER);
  }
  if(mp4Out) {
    mp4Writer = std::make_unique<mp4::Writer>();
    if(!mp4Writer->open(out, outW, outH, options.frameMs, error)) return false;
  }

  std::vector<uint32_t> canvas(size_t(s.w) * s.h, CLEAR);
  std::vector<uint32_t> frame;
  std::vector<uint32_t> before;  // the frame before, for the rectangle that changed
  std::vector<uint32_t> rect;
  Reader reader;
  reader.open(recording);
  Patch patch;
  int lastW = 0;
  int lastH = 0;
  for(int i = 0; i < s.steps; i++) {
    if(!reader.next(patch)) {
      error = "the recording can't be read";
      return false;
    }
    bool resized = patch.imageW != lastW || patch.imageH != lastH;
    if(resized) std::fill(canvas.begin(), canvas.end(), CLEAR);
    pasteRect(patch.px.data(), patch.x, patch.y, patch.w, patch.h, canvas.data(), s.w);
    lastW = patch.imageW;
    lastH = patch.imageH;
    if(scaled) frame = resamplePixels(canvas.data(), s.w, s.h, outW, outH, options.resample, false);
    else frame = canvas;

    bool last = i == s.steps - 1;
    int ms = options.frameMs;
    if(last) ms += options.holdMs;
    // APNG and GIF store what changed since the frame before (a pixel when nothing did)
    Patch changed;
    changed.w = outW;
    changed.h = outH;
    bool whole = i == 0;
    if(!whole && !changedRect(before, frame, outW, outH, changed)) {
      changed.x = 0;
      changed.y = 0;
      changed.w = 1;
      changed.h = 1;
    }
    rect.resize(size_t(changed.w) * changed.h);
    copyRect(frame.data(), outW, changed.x, changed.y, changed.w, changed.h, rect.data());

    if(webpWriter && !webpWriter->add(frame.data(), ms)) {
      error = "can't encode WebP";
      return false;
    }
    if(apngWriter) apngWriter->add(changed.x, changed.y, changed.w, changed.h, rect.data(), ms);
    if(gifWriter && gifWhole) gifWriter->add(0, 0, outW, outH, frame.data(), ms);
    if(gifWriter && !gifWhole) gifWriter->add(changed.x, changed.y, changed.w, changed.h, rect.data(), ms);
    // A video has one frame rate: the last frame is written again for the hold
    int repeats = 1;
    if(last) repeats += int(std::lround(double(options.holdMs) / options.frameMs));
    if(mp4Writer && !mp4Writer->add(frame.data(), repeats, error)) return false;
    before.swap(frame);
    progress = float(i + 1) / float(s.steps);
  }
  if(mp4Writer) return mp4Writer->finish(error);
  std::vector<uint8_t> bytes;
  if(webpWriter) bytes = webpWriter->finish(error);
  if(apngWriter) bytes = apngWriter->finish();
  if(gifWriter) bytes = gifWriter->finish();
  if(bytes.empty()) return false;
  return writeFileAtomic(out, bytes, error);
}
#pragma endregion

#pragma region [ View ]
namespace {
// The average of the image pixels under one output pixel (x, y: its top-left in image pixels; size: its
// side in image pixels); pixels past the image count as transparent
uint32_t averageUnder(const std::vector<uint32_t>& image, int w, int h, double x, double y, double size) {
  int x0 = int(std::floor(x));
  int y0 = int(std::floor(y));
  int x1 = std::max(x0 + 1, int(std::floor(x + size)));
  int y1 = std::max(y0 + 1, int(std::floor(y + size)));
  double area = double(x1 - x0) * double(y1 - y0);
  double alpha = 0;
  double red = 0;
  double green = 0;
  double blue = 0;
  for(int sy = std::max(0, y0); sy < std::min(h, y1); sy++) {
    for(int sx = std::max(0, x0); sx < std::min(w, x1); sx++) {
      Color c = Color::unpack(image[size_t(sy) * w + sx]);
      alpha += c.a;
      red += c.r * c.a;
      green += c.g * c.a;
      blue += c.b * c.a;
    }
  }
  if(alpha <= 0) return CLEAR;
  Color out;
  out.a = uint8_t(std::lround(alpha / area));
  out.r = uint8_t(std::lround(red / alpha));
  out.g = uint8_t(std::lround(green / alpha));
  out.b = uint8_t(std::lround(blue / alpha));
  return out.pack();
}
}

std::vector<uint32_t> viewPixels(const std::vector<uint32_t>& image, int w, int h,
                                 double cx, double cy, double zoom) {
  std::vector<uint32_t> out(size_t(w) * h, CLEAR);
  double step = 1.0 / zoom;  // image pixels per output pixel
  double left = cx - w / 2.0 * step;
  double top = cy - h / 2.0 * step;
  bool zoomedIn = zoom >= 1;
  for(int oy = 0; oy < h; oy++) {
    double iy = top + oy * step;
    for(int ox = 0; ox < w; ox++) {
      double ix = left + ox * step;
      uint32_t& pixel = out[size_t(oy) * w + ox];
      if(!zoomedIn) {
        pixel = averageUnder(image, w, h, ix, iy, step);
        continue;
      }
      int sx = int(std::floor(ix + step / 2));
      int sy = int(std::floor(iy + step / 2));
      bool inside = sx >= 0 && sy >= 0 && sx < w && sy < h;
      if(inside) pixel = image[size_t(sy) * w + sx];
    }
  }
  return out;
}
#pragma endregion

}
