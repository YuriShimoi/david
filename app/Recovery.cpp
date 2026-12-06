// Autosave and crash recovery: a background copy of the open document, offered back after a crash
#include "app/App.h"
#include "core/io/Formats.h"
#include "core/io/Png.h"
#include "platform/Crash.h"
#include "platform/Log.h"
#include "platform/Paths.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace david {

namespace {
namespace fs = std::filesystem;

const uint64_t MINUTE_MS = 60 * 1000;
const int KEEP_ORPHANS_DAYS = 14;  // copies no start offered back (several crashes in a row) go after this

std::string stemOf(const std::string& file) {
  return pathToUtf8(pathFromUtf8(file).stem());
}

std::string clockTime() {
  std::time_t now = std::time(nullptr);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
  char text[32];
  std::snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                tm.tm_min);
  return text;
}

size_t imageBytes(const Document& doc) {
  size_t bytes = 0;
  for(auto& layer : doc.layers) bytes += layer->allocatedBytes();
  return bytes;
}

void removeOldCopies(const std::string& folder, const std::string& keepStem) {
  std::error_code ec;
  auto oldest = fs::file_time_type::clock::now() - std::chrono::hours(24 * KEEP_ORPHANS_DAYS);
  for(auto& entry : fs::directory_iterator(pathFromUtf8(folder), ec)) {
    bool kept = pathToUtf8(entry.path().stem()) == keepStem;
    if(kept || entry.last_write_time(ec) > oldest) continue;
    fs::remove_all(entry.path(), ec);
  }
}

std::string copyBase(const std::string& folder, uint64_t tabId) {
  return folder + std::to_string(tabId);
}
}

std::string App::recoveryFolder() const {
  return paths::configDir() + "recovery/";
}

// One folder per session, one copy per changed tab
std::string App::sessionFolder() const {
  return recoveryFolder() + _recoveryStem + "/";
}

// The newest folder of copies left by a session that is gone: it ended without a clean exit, or its start
// question was never answered. Copies of other running copies of David are left alone.
void App::findRecoveryOffer() {
  _recoveryStem = stemOf(log::file());
  std::string stem;
  std::error_code ec;
  for(auto& entry : fs::directory_iterator(pathFromUtf8(recoveryFolder()), ec)) {
    if(!entry.is_directory(ec)) continue;
    std::string candidate = pathToUtf8(entry.path().filename());
    bool taken = candidate == _recoveryStem || log::running(candidate + ".log");
    // Stems hold the session's start time, so the larger one is newer
    if(!taken && candidate > stem) stem = candidate;
  }
  removeOldCopies(recoveryFolder(), stem);
  if(stem.empty()) return;
  std::string folder = recoveryFolder() + stem + "/";
  RecoveryOffer offer;
  offer.stem = stem;
  for(auto& entry : fs::directory_iterator(pathFromUtf8(folder), ec)) {
    if(pathToUtf8(entry.path().extension()) != ".david") continue;
    std::string copy = pathToUtf8(entry.path());
    std::string info = folder + pathToUtf8(entry.path().stem()) + ".json";
    std::ifstream in(pathFromUtf8(info));
    auto j = nlohmann::json::parse(in, nullptr, false);
    if(j.is_discarded()) j = nlohmann::json::object();
    RecoveryImage image;
    image.copy = copy;
    image.path = j.value("path", "");
    image.layers = j.value("layers", 0);
    offer.images.push_back(image);
    std::string saved = j.value("saved", "");
    if(saved > offer.time) offer.time = saved;
  }
  if(offer.images.empty()) {
    fs::remove_all(pathFromUtf8(folder), ec);
    return;
  }
  _offer = offer;
  log::info("autosave of the last session found (" + _offer.time + ", " + std::to_string(_offer.images.size()) +
            " images)");
}

// Called by the 1 s tick. When the timer is due, each changed image gets a copy, one per tick.
void App::tickAutosave() {
  if(_autosaveRunning) return;
  if(_autosaveThread.joinable()) _autosaveThread.join();
  if(_recoveryWritten) {
    int done = tabIndex(_autosaveTabId);
    if(done >= 0) _tabs[done].recoveryWritten = true;
    _recoveryWritten = false;
  }
  // A saved image needs no copy
  for(int i = 0; i < int(_tabs.size()); i++) {
    DocTab& t = _tabs[i];
    if(tabDoc(i).modified() || !t.recoveryWritten) continue;
    removeRecovery(t.id);
    t.recoveryWritten = false;
  }
  uint64_t now = SDL_GetTicks();
  uint64_t every = _autosaveTestMs ? _autosaveTestMs : uint64_t(_cfg.autosaveMinutes) * MINUTE_MS;
  if(!every) {
    _nextAutosaveAt = 0;
    return;
  }
  if(!_nextAutosaveAt) _nextAutosaveAt = now + every;
  if(now < _nextAutosaveAt) return;
  for(int i = 0; i < int(_tabs.size()); i++) {
    const Document& d = tabDoc(i);
    bool unchanged = !d.modified() || d.revision == _tabs[i].autosavedRevision;
    if(unchanged) continue;
    // Not in the middle of a stroke or a drag: try again on the next tick
    bool editing = i == _activeTab && (tool().busy() || _gesture != EGesture::None);
    if(editing) return;
    startAutosave(i);
    return;
  }
  _nextAutosaveAt = now + every;
}

void App::startAutosave(int tabIndex) {
  DocTab& tab = _tabs[tabIndex];
  const Document& doc = tabDoc(tabIndex);
  // The copy doubles the image's memory for a moment: skip it when that could push the system out of memory
  uint64_t neededMb = imageBytes(doc) / (1024 * 1024);
  uint64_t freeMb = crash::freeMemoryMb();
  tab.autosavedRevision = doc.revision;
  if(neededMb * 2 > freeMb) {
    log::warn("autosave skipped: the image needs " + std::to_string(neededMb) + " MB, " + std::to_string(freeMb) +
              " MB free");
    return;
  }
  uint64_t started = SDL_GetTicks();
  std::unique_ptr<Document> copy = doc.copyForSave();
  uint64_t copyMs = SDL_GetTicks() - started;
  std::error_code ec;
  fs::create_directories(pathFromUtf8(sessionFolder()), ec);
  std::string base = copyBase(sessionFolder(), tab.id);
  _autosaveTabId = tab.id;
  _autosaveRunning = true;
  _autosaveThread = std::thread([this, copy = std::move(copy), base, copyMs] {
    uint64_t writeStart = SDL_GetTicks();
    std::string err;
    std::vector<uint8_t> bytes = davidSaveFast(*copy, err);
    bool ok = !bytes.empty() && writeFileAtomic(base + ".david", bytes, err);
    if(ok) {
      nlohmann::json j;
      j["path"] = copy->path;
      j["saved"] = clockTime();
      j["layers"] = copy->layers.size();
      std::ofstream(pathFromUtf8(base + ".json")) << j.dump(2);
      _recoveryWritten = true;
      uint64_t writeMs = SDL_GetTicks() - writeStart;
      log::info("autosaved " + std::to_string(copy->layers.size()) + " layers, " +
                std::to_string(bytes.size() / 1024) + " KB (copy " + std::to_string(copyMs) + " ms, write " +
                std::to_string(writeMs) + " ms)");
    } else {
      log::error("autosave failed: " + (err.empty() ? std::string("no data") : err));
    }
    _autosaveRunning = false;
  });
}

void App::finishAutosave(bool removeCopy) {
  if(_autosaveThread.joinable()) _autosaveThread.join();
  if(!removeCopy) return;
  std::error_code ec;
  fs::remove_all(pathFromUtf8(sessionFolder()), ec);
}

void App::removeRecovery(uint64_t tabId) {
  std::error_code ec;
  std::string base = copyBase(sessionFolder(), tabId);
  fs::remove(pathFromUtf8(base + ".david"), ec);
  fs::remove(pathFromUtf8(base + ".json"), ec);
}

// Every copy comes back in its own tab, under its own name and unsaved, so closing still asks to save it
void App::restoreRecovery() {
  std::error_code ec;
  fs::create_directories(pathFromUtf8(sessionFolder()), ec);
  for(const RecoveryImage& image : _offer.images) {
    std::string err;
    log::info("restoring the autosave " + image.copy);
    auto doc = loadImage(image.copy, err);
    if(!doc) {
      log::error("restore failed: " + err);
      _error = err;
      _popup = "error";
      continue;
    }
    doc->path = image.path;
    doc->history.markDirty();
    if(!doc->palette.empty()) _cfg.tools.palette.colors = doc->palette;
    openDocument(std::move(doc));
    // The copy becomes this session's, so it is offered again if this session closes unexpectedly too
    DocTab& tab = _tabs[_activeTab];
    std::string mine = copyBase(sessionFolder(), tab.id);
    std::string from = image.copy.substr(0, image.copy.size() - std::string(".david").size());
    fs::rename(pathFromUtf8(from + ".david"), pathFromUtf8(mine + ".david"), ec);
    fs::rename(pathFromUtf8(from + ".json"), pathFromUtf8(mine + ".json"), ec);
    tab.recoveryWritten = true;
    tab.autosavedRevision = _doc->revision;
  }
  fs::remove_all(pathFromUtf8(recoveryFolder() + _offer.stem), ec);
  _offer = {};
}

void App::discardRecovery() {
  log::info("autosave of " + _offer.stem + " discarded");
  std::error_code ec;
  fs::remove_all(pathFromUtf8(recoveryFolder() + _offer.stem), ec);
  _offer = {};
}

}
