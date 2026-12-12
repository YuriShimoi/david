// MP4 (H.264) through Media Foundation's sink writer
#include "core/io/Video.h"

#ifdef _WIN32
#include "core/io/Png.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

namespace david::mp4 {

namespace {
// The H.264 encoder refuses smaller pictures
const int MIN_SIDE = 64;
// Media Foundation counts time in 100 ns units
const LONGLONG UNITS_PER_MS = 10000;

template <class T>
void release(T*& p) {
  if(p) p->Release();
  p = nullptr;
}

int padded(int side) {
  int even = side + side % 2;
  return std::max(MIN_SIDE, even);
}

struct Rgb {
  float r = 0;
  float g = 0;
  float b = 0;
};

// The pixel over white
Rgb onWhite(uint32_t c) {
  float a = float(c >> 24) / 255.f;
  float white = 255.f * (1 - a);
  Rgb out;
  out.r = float(c & 0xFF) * a + white;
  out.g = float((c >> 8) & 0xFF) * a + white;
  out.b = float((c >> 16) & 0xFF) * a + white;
  return out;
}

uint8_t toByte(float v) {
  return uint8_t(std::clamp(std::lround(v), 0L, 255L));
}

// RGB to limited-range YCbCr (16..235). The stream carries no color tag, so players guess the matrix from
// the picture size: BT.709 for HD, BT.601 below it.
struct Matrix {
  float yr, yg, yb;
  float ur, ug, ub;
  float vr, vg, vb;
};
const Matrix BT601 = { 0.2568f, 0.5041f, 0.0979f, -0.1482f, -0.2910f, 0.4392f, 0.4392f, -0.3678f, -0.0714f };
const Matrix BT709 = { 0.1826f, 0.6142f, 0.0620f, -0.1006f, -0.3386f, 0.4392f, 0.4392f, -0.3989f, -0.0403f };

bool isHd(int w, int h) {
  return w >= 1280 || h > 576;
}

uint8_t luma(const Matrix& m, const Rgb& c) {
  return toByte(16 + m.yr * c.r + m.yg * c.g + m.yb * c.b);
}

uint8_t blueDiff(const Matrix& m, const Rgb& c) {
  return toByte(128 + m.ur * c.r + m.ug * c.g + m.ub * c.b);
}

uint8_t redDiff(const Matrix& m, const Rgb& c) {
  return toByte(128 + m.vr * c.r + m.vg * c.g + m.vb * c.b);
}
}

struct Writer::Impl {
  IMFSinkWriter* writer = nullptr;
  DWORD stream = 0;
  int w = 0;
  int h = 0;
  int outW = 0;
  int outH = 0;
  int frameMs = 100;
  LONGLONG time = 0;
  bool comStarted = false;
  bool mfStarted = false;
  std::string path;
  std::string partPath;
  std::vector<uint8_t> nv12;

  ~Impl() {
    release(writer);
    if(mfStarted) MFShutdown();
    if(comStarted) CoUninitialize();
  }

  // The frame as NV12: the luma plane, then blue and red differences side by side at half size
  void convert(const uint32_t* px) {
    const Matrix& matrix = isHd(outW, outH) ? BT709 : BT601;
    std::vector<Rgb> rgb(size_t(outW) * outH);
    for(int y = 0; y < outH; y++) {
      int sy = std::min(y, h - 1);
      for(int x = 0; x < outW; x++) {
        int sx = std::min(x, w - 1);
        rgb[size_t(y) * outW + x] = onWhite(px[size_t(sy) * w + sx]);
      }
    }
    nv12.resize(size_t(outW) * outH * 3 / 2);
    for(size_t i = 0; i < rgb.size(); i++) nv12[i] = luma(matrix, rgb[i]);
    uint8_t* chroma = nv12.data() + size_t(outW) * outH;
    for(int y = 0; y < outH; y += 2) {
      for(int x = 0; x < outW; x += 2) {
        const Rgb& a = rgb[size_t(y) * outW + x];
        const Rgb& b = rgb[size_t(y) * outW + x + 1];
        const Rgb& c = rgb[size_t(y + 1) * outW + x];
        const Rgb& d = rgb[size_t(y + 1) * outW + x + 1];
        Rgb mean;
        mean.r = (a.r + b.r + c.r + d.r) / 4;
        mean.g = (a.g + b.g + c.g + d.g) / 4;
        mean.b = (a.b + b.b + c.b + d.b) / 4;
        uint8_t* pair = chroma + size_t(y / 2) * outW + x;
        pair[0] = blueDiff(matrix, mean);
        pair[1] = redDiff(matrix, mean);
      }
    }
  }

  bool writeFrame(std::string& error) {
    DWORD size = DWORD(nv12.size());
    IMFMediaBuffer* buffer = nullptr;
    IMFSample* sample = nullptr;
    bool ok = SUCCEEDED(MFCreateMemoryBuffer(size, &buffer));
    BYTE* data = nullptr;
    if(ok) ok = SUCCEEDED(buffer->Lock(&data, nullptr, nullptr));
    if(ok) {
      std::copy(nv12.begin(), nv12.end(), data);
      buffer->Unlock();
      ok = SUCCEEDED(buffer->SetCurrentLength(size));
    }
    if(ok) ok = SUCCEEDED(MFCreateSample(&sample));
    if(ok) ok = SUCCEEDED(sample->AddBuffer(buffer));
    LONGLONG duration = LONGLONG(frameMs) * UNITS_PER_MS;
    if(ok) ok = SUCCEEDED(sample->SetSampleTime(time));
    if(ok) ok = SUCCEEDED(sample->SetSampleDuration(duration));
    if(ok) ok = SUCCEEDED(writer->WriteSample(stream, sample));
    release(sample);
    release(buffer);
    if(!ok) error = "the video encoder refused a frame";
    time += duration;
    return ok;
  }
};

bool available() {
  return true;
}

Writer::Writer() : _impl(new Impl) {}

Writer::~Writer() {
  std::string path = _impl->partPath;
  bool unfinished = _impl->writer != nullptr;
  delete _impl;
  // A video never finished leaves no half file behind
  std::error_code ec;
  if(unfinished) std::filesystem::remove(pathFromUtf8(path), ec);
}

bool Writer::open(const std::string& path, int w, int h, int frameMs, std::string& error) {
  Impl& m = *_impl;
  m.w = w;
  m.h = h;
  m.outW = padded(w);
  m.outH = padded(h);
  m.frameMs = std::max(1, frameMs);
  m.path = path;
  m.partPath = path + ".part";
  if(m.outW > MAX_WIDTH || m.outH > MAX_HEIGHT) {
    error = "the image is too big for MP4 (4096 × 2304 pixels at most), pick WebP or APNG";
    return false;
  }
  HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  m.comStarted = SUCCEEDED(com);
  m.mfStarted = SUCCEEDED(MFStartup(MF_VERSION));
  if(!m.mfStarted) {
    error = "Media Foundation isn't available";
    return false;
  }
  // The sink writer picks the container from the file name, so the half-written file still ends in .mp4
  std::wstring wide = pathFromUtf8(m.partPath).wstring() + L".mp4";
  m.partPath += ".mp4";
  IMFAttributes* attrs = nullptr;
  MFCreateAttributes(&attrs, 1);
  attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
  HRESULT made = MFCreateSinkWriterFromURL(wide.c_str(), nullptr, attrs, &m.writer);
  release(attrs);
  if(FAILED(made)) {
    error = "can't create the video file";
    return false;
  }

  bool hd = isHd(m.outW, m.outH);
  double fps = 1000.0 / m.frameMs;
  double bits = double(m.outW) * m.outH * fps * 0.3;
  UINT32 bitrate = UINT32(std::clamp(bits, 2e6, 60e6));
  IMFMediaType* out = nullptr;
  IMFMediaType* in = nullptr;
  bool ok = SUCCEEDED(MFCreateMediaType(&out));
  if(ok) {
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    MFSetAttributeSize(out, MF_MT_FRAME_SIZE, m.outW, m.outH);
    MFSetAttributeRatio(out, MF_MT_FRAME_RATE, 1000, m.frameMs);
    MFSetAttributeRatio(out, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    ok = SUCCEEDED(m.writer->AddStream(out, &m.stream));
  }
  if(ok) ok = SUCCEEDED(MFCreateMediaType(&in));
  if(ok) {
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    in->SetUINT32(MF_MT_YUV_MATRIX, hd ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601);
    in->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    MFSetAttributeSize(in, MF_MT_FRAME_SIZE, m.outW, m.outH);
    MFSetAttributeRatio(in, MF_MT_FRAME_RATE, 1000, m.frameMs);
    MFSetAttributeRatio(in, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    ok = SUCCEEDED(m.writer->SetInputMediaType(m.stream, in, nullptr));
  }
  if(ok) ok = SUCCEEDED(m.writer->BeginWriting());
  release(in);
  release(out);
  if(!ok) error = "the H.264 encoder can't take this picture size";
  return ok;
}

bool Writer::add(const uint32_t* px, int repeats, std::string& error) {
  Impl& m = *_impl;
  m.convert(px);
  for(int i = 0; i < repeats; i++) {
    if(!m.writeFrame(error)) return false;
  }
  return true;
}

bool Writer::finish(std::string& error) {
  Impl& m = *_impl;
  bool ok = SUCCEEDED(m.writer->Finalize());
  release(m.writer);
  if(!ok) {
    error = "the video couldn't be finished";
    return false;
  }
  std::error_code ec;
  std::filesystem::rename(pathFromUtf8(m.partPath), pathFromUtf8(m.path), ec);
  if(ec) {
    error = "can't move the video into place: " + ec.message();
    std::filesystem::remove(pathFromUtf8(m.partPath), ec);
    return false;
  }
  return true;
}

}

#else

namespace david::mp4 {

struct Writer::Impl {};

bool available() {
  return false;
}

Writer::Writer() {}

Writer::~Writer() {}

bool Writer::open(const std::string&, int, int, int, std::string& error) {
  error = "MP4 isn't available on this system";
  return false;
}

bool Writer::add(const uint32_t*, int, std::string& error) {
  error = "MP4 isn't available on this system";
  return false;
}

bool Writer::finish(std::string& error) {
  error = "MP4 isn't available on this system";
  return false;
}

}

#endif
