// Saving the active image: small images at once, big ones by a worker from a copy, with a progress bar
#include "app/App.h"
#include "core/io/Formats.h"
#include "core/io/Png.h"
#include "platform/Crash.h"
#include "platform/Log.h"
#include "ui/I18n.h"
#include <imgui.h>

namespace david {

namespace {
const size_t MB = 1024 * 1024;
}

bool App::saveTo(const std::string& path, std::function<void()> after) {
  commitTool();
  waitForBackgroundSave();
  _doc->palette = _cfg.tools.palette.colors;
  size_t neededMb = imageBytes(*_doc) / MB;
  // The copy doubles the image's memory for a moment: without room for it the save runs at once
  bool big = neededMb >= _backgroundSaveMb;
  bool roomForCopy = neededMb * 2 < crash::freeMemoryMb();
  // A mod's format runs the mod's code, which may not expect a second thread: those save at once
  const FileFormat* format = formatFor(path);
  bool builtIn = format && format->owner.empty();
  if(big && roomForCopy && builtIn) {
    saveInBackground(path, std::move(after));
    return true;
  }
  if(big) log::warn("saving without a copy: " + std::to_string(neededMb) + " MB image, too little free memory");
  std::string err;
  log::info("saving " + path + " (" + std::to_string(_doc->layers.size()) + " layers)");
  uint64_t started = SDL_GetTicks();
  if(!saveImage(*_doc, path, err)) {
    log::error("save failed: " + err);
    _error = err;
    _popup = "error";
    return false;
  }
  log::info("saved in " + std::to_string(SDL_GetTicks() - started) + " ms");
  _doc->path = path;
  _doc->history.markClean();
  _doc->onChanged();
  if(after) after();
  return true;
}

void App::saveInBackground(const std::string& path, std::function<void()> after) {
  uint64_t started = SDL_GetTicks();
  std::unique_ptr<Document> copy = _doc->copyForSave();
  uint64_t copyMs = SDL_GetTicks() - started;
  _saveJob = {};
  _saveJob.path = path;
  _saveJob.name = pathToUtf8(pathFromUtf8(path).filename());
  _saveJob.tabId = _tabs[_activeTab].id;
  _saveJob.state = _doc->history.state();
  _saveJob.started = started;
  _saveJob.after = std::move(after);
  _saveProgress.done = 0;
  _saveProgress.total = 0;
  log::info("saving " + path + " in the background (" + std::to_string(copy->layers.size()) + " layers, copy " +
            std::to_string(copyMs) + " ms)");
  _saveRunning = true;
  _saveThread = std::thread([this, copy = std::move(copy), path] {
    reportSaveProgress(&_saveProgress);
    std::string err;
    _saveJob.ok = saveImage(*copy, path, err);
    _saveJob.error = err;
    reportSaveProgress(nullptr);
    _saveRunning = false;
  });
}

void App::pollBackgroundSave() {
  if(_saveRunning || !_saveThread.joinable()) return;
  finishBackgroundSave();
}

void App::waitForBackgroundSave() {
  if(!_saveThread.joinable()) return;
  finishBackgroundSave();
}

// On the main thread, after the worker: the tab learns its new path and, when nothing changed since the copy, is clean
void App::finishBackgroundSave() {
  _saveThread.join();
  SaveJob job = std::move(_saveJob);
  _saveJob = {};
  uint64_t ms = SDL_GetTicks() - job.started;
  if(!job.ok) {
    log::error("save failed: " + job.error);
    _error = job.error;
    if(_quitAfterSave) _error += std::string("\n\n") + tr("Quitting was cancelled so the image isn't lost.");
    _popup = "error";
    _quitAfterSave = false;
    return;
  }
  log::info("saved in " + std::to_string(ms) + " ms");
  int index = tabIndex(job.tabId);
  if(index >= 0) {
    Document& doc = tabDoc(index);
    doc.path = job.path;
    // The file now holds the state the copy was taken at, whatever was done since (undo back to it is clean)
    doc.history.markCleanAt(job.state);
    doc.onChanged();
  }
  // A save that was part of closing or quitting goes on with it; otherwise a quit asked for meanwhile starts now
  bool continues = bool(job.after);
  if(continues) job.after();
  if(continues) _quitAfterSave = false;
  if(_quitAfterSave) {
    _quitAfterSave = false;
    requestQuit();
  }
}

// In the status bar while a background save runs: the file name and how many of its parts are written
void App::drawSaveProgress() {
  if(!_saveRunning) return;
  ImGui::SameLine(0, 24 * _dpi);
  // A quit or mod change asked for meanwhile waits for the file: say so
  const char* waiting = _quitAfterSave ? tr("Saving, then quitting") : tr("Saving");
  ImGui::TextDisabled("%s %s", waiting, _saveJob.name.c_str());
  ImGui::SameLine();
  int total = _saveProgress.total;
  int done = _saveProgress.done;
  // Before the parts are counted, and while the file is written, the bar only shows that work goes on
  bool counted = total > 0 && done < total;
  float fraction = counted ? float(done) / float(total) : -float(ImGui::GetTime());
  ImGui::ProgressBar(fraction, { 140 * _dpi, ImGui::GetTextLineHeight() });
}

}
