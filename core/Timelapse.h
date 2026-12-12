#pragma once
#include "core/Resize.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// A timelapse: the image after each kept step, written to a recording file as it goes, and turned into an
// animated file at the end
namespace david::timelapse {

// One kept step: the image size at that step and the rectangle that changed since the step before (the
// whole image for the first step and after a size change), straight RGBA
struct Patch {
  int imageW = 0;
  int imageH = 0;
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  std::vector<uint32_t> px;
};

// Appends steps to a recording file from a worker thread. add() hands over the whole image and returns at
// once; it waits only while the worker still holds the image before. A step that changes no pixel adds
// nothing. Each step is flushed, so a crash keeps what was recorded.
class Recorder {
public:
  ~Recorder();
  bool start(const std::string& path, std::string& error);
  // After stop(): goes on adding to the same file, from the last image it wrote
  bool resume(const std::string& path, std::string& error);
  void add(std::vector<uint32_t> px, int w, int h);
  // Writes what is left and closes the file
  void stop();
  // Steps in the file so far
  int steps() const { return _steps; }
  bool failed() const { return _failed; }

private:
  void run();
  void record(std::vector<uint32_t>& px, int w, int h);
  void write(const Patch& patch);

  std::ofstream _file;
  std::thread _thread;
  std::mutex _mutex;
  std::condition_variable _wake;
  std::vector<uint32_t> _next;  // the image waiting for the worker
  int _nextW = 0;
  int _nextH = 0;
  bool _hasNext = false;
  bool _stopping = false;
  std::vector<uint32_t> _last;  // the last image written (worker only)
  int _lastW = 0;
  int _lastH = 0;
  std::atomic<int> _steps = 0;
  std::atomic<bool> _failed = false;
};

// Reads a recording's steps back in order
class Reader {
public:
  bool open(const std::string& path);
  // False at the end, or at a last step cut short
  bool next(Patch& patch);

private:
  std::ifstream _file;
};

enum class EFormat { WebP = 0, Apng = 1, Gif = 2, Mp4 = 3 };
// The file name extension of a format, with its dot
const char* extension(EFormat format);

struct ExportOptions {
  EFormat format = EFormat::WebP;
  int frameMs = 100;
  int holdMs = 2000;  // the last frame stays this much longer
  int scalePercent = 100;
  EResample resample = EResample::Nearest;
};

// The output size for a w × h recording at a scale, keeping its ratio (1 px a side at least)
void scaledSize(int w, int h, int percent, int& outW, int& outH);

// The recording as a looping animation (a video for MP4) at the largest image size it had (a smaller step
// sits at the top-left, on transparent pixels); progress goes from 0 to 1
bool exportFile(const std::string& recording, const std::string& out, const ExportOptions& options,
                std::atomic<float>& progress, std::string& error);

// What a view shows, at the image's own size: (cx, cy) is the view center in image pixels and zoom the
// screen pixels per image pixel; nearest pixel when zoomed in, the average when zoomed out, transparent
// outside the image
std::vector<uint32_t> viewPixels(const std::vector<uint32_t>& image, int w, int h,
                                 double cx, double cy, double zoom);

}
