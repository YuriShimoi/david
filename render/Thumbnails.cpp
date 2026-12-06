#include "render/Thumbnails.h"
#include "core/Document.h"
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <vector>

namespace david {

namespace {
// Opening a file with many layers spreads their first builds over frames
const int BUILDS_PER_FRAME = 4;
// While painting, rebuild at most ~6 times a second
const uint64_t PAINT_REBUILD_MS = 150;
// A tile's share is kept only while it is small (big for tiny images, which are quick to redo)
const int PART_CACHE_BINS = 256;

void thumbSize(const Layer& layer, int maxSize, int& w, int& h) {
  double scale = std::min(1.0, double(maxSize) / std::max(layer.width(), layer.height()));
  w = std::max(1, int(layer.width() * scale));
  h = std::max(1, int(layer.height() * scale));
}
}

void Thumbnails::beginFrame() {
  _builds = 0;
  _pending = false;
}

Thumbnails::Thumb Thumbnails::get(const Layer& layer, int maxSize) {
  uint64_t sig = 1469598103934665603ull;
  for(int ty = 0; ty < layer.tilesY(); ty++)
    for(int tx = 0; tx < layer.tilesX(); tx++) {
      const Tile* t = layer.tile(tx, ty);
      sig = (sig ^ (t ? t->revision() : 0)) * 1099511628211ull;
    }

  Entry& e = _map[layer.id()];
  uint64_t now = SDL_GetTicks();
  bool stale = e.signature != sig || e.maxSize != maxSize;
  if(e.thumb.tex && !stale) return e.thumb;
  // Held back while painting: frames keep coming until the rebuild, or an idle app would keep the old one
  if(e.thumb.tex && now - e.built < PAINT_REBUILD_MS) {
    _pending = true;
    return e.thumb;
  }
  if(_builds >= BUILDS_PER_FRAME) {
    _pending = true;
    if(e.thumb.tex) return e.thumb;
    Thumb waiting;
    thumbSize(layer, maxSize, waiting.w, waiting.h);
    return waiting;
  }
  _builds++;
  int w = 0;
  int h = 0;
  thumbSize(layer, maxSize, w, h);
  build(e, layer, w, h);
  e.signature = sig;
  e.built = now;
  e.maxSize = maxSize;
  return e.thumb;
}

Thumbnails::Bins Thumbnails::binsFor(int layerW, int layerH, int w, int h) {
  Bins bins;
  bins.x.resize(size_t(layerW));
  bins.y.resize(size_t(layerH));
  bins.countX.assign(size_t(w), 0);
  bins.countY.assign(size_t(h), 0);
  for(int x = 0; x < layerW; x++) {
    bins.x[x] = std::min(w - 1, int(int64_t(x) * w / layerW));
    bins.countX[bins.x[x]]++;
  }
  for(int y = 0; y < layerH; y++) {
    bins.y[y] = std::min(h - 1, int(int64_t(y) * h / layerH));
    bins.countY[bins.y[y]]++;
  }
  return bins;
}

// Area average with premultiplied alpha, so thin lines and small details still show (point sampling skipped
// them, and the thumbnail looked different from the canvas)
void Thumbnails::sumTile(const Tile& tile, int tx, int ty, int layerW, int layerH, const Bins& bins, TilePart& part) {
  int x0 = tx * Tile::SIZE;
  int y0 = ty * Tile::SIZE;
  int x1 = std::min(layerW, x0 + Tile::SIZE);
  int y1 = std::min(layerH, y0 + Tile::SIZE);
  part.bx = bins.x[x0];
  part.by = bins.y[y0];
  part.bw = bins.x[x1 - 1] - part.bx + 1;
  part.bh = bins.y[y1 - 1] - part.by + 1;
  part.sums.assign(size_t(part.bw) * part.bh * 4, 0);
  for(int y = y0; y < y1; y++) {
    const uint32_t* row = tile.data() + (y - y0) * Tile::SIZE;
    uint64_t* srow = part.sums.data() + size_t(bins.y[y] - part.by) * part.bw * 4;
    for(int x = x0; x < x1; x++) {
      uint32_t c = row[x - x0];
      uint32_t a = c >> 24;
      if(!a) continue;
      uint64_t* s = srow + size_t(bins.x[x] - part.bx) * 4;
      s[0] += (c & 0xFF) * a;
      s[1] += ((c >> 8) & 0xFF) * a;
      s[2] += ((c >> 16) & 0xFF) * a;
      s[3] += a;
    }
  }
  part.revision = tile.revision();
}

void Thumbnails::addPart(const TilePart& part, int w, std::vector<uint64_t>& sum) {
  for(int y = 0; y < part.bh; y++) {
    const uint64_t* src = part.sums.data() + size_t(y) * part.bw * 4;
    uint64_t* dst = sum.data() + (size_t(part.by + y) * w + part.bx) * 4;
    for(int i = 0; i < part.bw * 4; i++) dst[i] += src[i];
  }
}

// Only the tiles that changed since the last build are summed again; missing tiles count as transparent
void Thumbnails::build(Entry& e, const Layer& layer, int w, int h) {
  int lw = layer.width();
  int lh = layer.height();
  size_t tileCount = size_t(layer.tilesX()) * layer.tilesY();
  bool reshaped = e.thumb.w != w || e.thumb.h != h || e.layerW != lw || e.layerH != lh || e.parts.size() != tileCount;
  if(reshaped) {
    e.parts.assign(tileCount, {});
    e.layerW = lw;
    e.layerH = lh;
  }
  Bins bins = binsFor(lw, lh, w, h);
  std::vector<uint64_t> sum(size_t(w) * h * 4, 0);
  for(int ty = 0; ty < layer.tilesY(); ty++)
    for(int tx = 0; tx < layer.tilesX(); tx++) {
      TilePart& part = e.parts[size_t(ty) * layer.tilesX() + tx];
      const Tile* t = layer.tile(tx, ty);
      if(!t) {
        part = {};
        continue;
      }
      if(part.revision == t->revision()) {
        addPart(part, w, sum);
        continue;
      }
      sumTile(*t, tx, ty, lw, lh, bins, part);
      addPart(part, w, sum);
      if(part.bw * part.bh > PART_CACHE_BINS) part = {};
    }
  std::vector<uint32_t> px(size_t(w) * h);
  for(int y = 0; y < h; y++)
    for(int x = 0; x < w; x++) {
      size_t i = size_t(y) * w + x;
      const uint64_t* s = sum.data() + i * 4;
      if(!s[3]) continue;
      uint64_t n = uint64_t(bins.countX[x]) * bins.countY[y];
      uint32_t r = uint32_t(s[0] / s[3]);
      uint32_t g = uint32_t(s[1] / s[3]);
      uint32_t b = uint32_t(s[2] / s[3]);
      uint32_t a = uint32_t((s[3] + n / 2) / n);
      px[i] = r | g << 8 | b << 16 | std::min(a, 255u) << 24;
    }

  if(!e.thumb.tex) glGenTextures(1, &e.thumb.tex);
  glBindTexture(GL_TEXTURE_2D, e.thumb.tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  e.thumb.w = w;
  e.thumb.h = h;
}

void Thumbnails::prune(const Document& doc) {
  for(auto it = _map.begin(); it != _map.end();) {
    if(!doc.findLayer(it->first)) { glDeleteTextures(1, &it->second.thumb.tex); it = _map.erase(it); }
    else ++it;
  }
}

void Thumbnails::clear() {
  for(auto& [id, e] : _map) glDeleteTextures(1, &e.thumb.tex);
  _map.clear();
}

}
