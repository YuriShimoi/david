#pragma once
#include <cstdint>
#include <string>

// MP4 video (H.264) from straight RGBA frames, through the system's encoder (Media Foundation on Windows;
// elsewhere available() is false)
namespace david::mp4 {

// The H.264 encoder's largest picture
const int MAX_WIDTH = 4096;
const int MAX_HEIGHT = 2304;

bool available();

// One frame rate for the whole video: a frame shown longer is written again. Transparent pixels sit on white.
// The picture is padded to even sides (and 64 px at least) by repeating the edge pixels.
class Writer {
public:
  Writer();
  ~Writer();
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

  bool open(const std::string& path, int w, int h, int frameMs, std::string& error);
  // Shows px (w × h) for `repeats` frames in a row
  bool add(const uint32_t* px, int repeats, std::string& error);
  bool finish(std::string& error);

private:
  struct Impl;
  Impl* _impl = nullptr;
};

}
