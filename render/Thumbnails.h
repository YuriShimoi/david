#pragma once
#include <glad/glad.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace david {

class Document;
class Layer;
class Tile;

// Small GL textures of each layer for the Layers window, rebuilt when the layer's tiles change
class Thumbnails {
public:
  struct Thumb { GLuint tex = 0; int w = 0, h = 0; };

  // Call once per frame before the first get: only a few thumbnails are built per frame
  void beginFrame();
  // A layer whose first build waits for a later frame comes back without a texture (tex 0)
  Thumb get(const Layer& layer, int maxSize);
  // Some thumbnail waited for a later frame (build budget or paint throttle): keep frames coming
  bool pending() const { return _pending; }
  void prune(const Document& doc);
  void clear();

private:
  // One tile's share of the thumbnail: premultiplied sums for the bins it covers
  struct TilePart {
    uint64_t revision = 0;
    int bx = 0, by = 0, bw = 0, bh = 0;
    std::vector<uint64_t> sums;
  };
  struct Entry {
    Thumb thumb;
    uint64_t signature = 0;
    uint64_t built = 0;
    int maxSize = 0;
    int layerW = 0, layerH = 0;
    std::vector<TilePart> parts;
  };
  struct Bins {
    std::vector<int> x, y;
    std::vector<uint32_t> countX, countY;
  };
  void build(Entry& e, const Layer& layer, int w, int h);
  static Bins binsFor(int layerW, int layerH, int w, int h);
  static void sumTile(const Tile& tile, int tx, int ty, int layerW, int layerH, const Bins& bins, TilePart& part);
  static void addPart(const TilePart& part, int w, std::vector<uint64_t>& sum);

  std::unordered_map<uint64_t, Entry> _map;
  int _builds = 0;
  bool _pending = false;
};

}
