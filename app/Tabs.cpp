// Document tabs: several images open at once. The active image stays in _doc and _nav, so the rest of the app
// works on it as before; the others wait in _tabs. Colors, tools and settings are shared by all of them.
#include "app/App.h"
#include "core/io/Png.h"
#include "platform/Log.h"
#include "platform/Paths.h"
#include "ui/I18n.h"
#include <imgui_internal.h>
#include <algorithm>
#include <filesystem>

namespace david {

#pragma region [ Tab state ]
int App::tabIndex(uint64_t id) const {
  for(int i = 0; i < int(_tabs.size()); i++)
    if(_tabs[i].id == id) return i;
  return -1;
}

Document& App::tabDoc(int index) {
  if(index == _activeTab) return *_doc;
  return *_tabs[index].doc;
}

// The file name, or Untitled-N for an image that was never saved
std::string App::tabName(int index) {
  const Document& d = tabDoc(index);
  if(!d.path.empty()) return pathToUtf8(pathFromUtf8(d.path).filename());
  return std::string(tr("Untitled")) + "-" + std::to_string(_tabs[index].untitled);
}

// The lowest N that no other open, never-saved image shows as Untitled-N
int App::freeUntitledNumber() {
  std::set<int> used;
  for(int i = 0; i < int(_tabs.size()); i++) {
    if(i == _activeTab) continue;
    if(_tabs[i].doc && _tabs[i].doc->path.empty()) used.insert(_tabs[i].untitled);
  }
  int number = 1;
  while(used.count(number)) number++;
  return number;
}

// The active image goes back to its tab, with its view
void App::parkActive() {
  if(_tabs.empty() || !_doc) return;
  DocTab& t = _tabs[_activeTab];
  t.doc = std::move(_doc);
  t.nav = _nav;
}

// Takes the image of tab `index` out to _doc and _nav
void App::unparkTab(int index) {
  DocTab& t = _tabs[index];
  _activeTab = index;
  _doc = std::move(t.doc);
  _nav = t.nav;
  _selectTabId = t.id;
  documentShown();
  log::info("tab " + tabName(index));
}
#pragma endregion

#pragma region [ Open, switch, close ]
// A new image gets its own tab; the blank image David starts with makes way if nothing was done to it
void App::openDocument(std::unique_ptr<Document> doc) {
  commitTool();
  bool untouched = _doc && _doc->path.empty() && !_doc->modified() && _doc->history.count() == 0;
  if(untouched) {
    setDocument(std::move(doc));
    return;
  }
  parkActive();
  DocTab tab;
  tab.id = _nextTabId++;
  _tabs.push_back(std::move(tab));
  _activeTab = int(_tabs.size()) - 1;
  _selectTabId = _tabs.back().id;
  setDocument(std::move(doc));
}

// A file that is already open goes to its tab instead of opening twice
bool App::showOpenTab(const std::string& path) {
  std::error_code ec;
  for(int i = 0; i < int(_tabs.size()); i++) {
    const std::string& open = tabDoc(i).path;
    if(open.empty()) continue;
    if(!std::filesystem::equivalent(pathFromUtf8(open), pathFromUtf8(path), ec)) continue;
    activateTab(i);
    return true;
  }
  return false;
}

void App::activateTab(int index) {
  if(index == _activeTab || index < 0 || index >= int(_tabs.size())) return;
  commitTool();
  parkActive();
  unparkTab(index);
}

void App::stepTab(int step) {
  int count = int(_tabs.size());
  if(count < 2) return;
  activateTab((_activeTab + step + count) % count);
}

// A changed image is shown and asked about first
void App::closeTab(uint64_t id) {
  int index = tabIndex(id);
  if(index < 0) return;
  // The image of the timelapse: the Timelapse window first; the image closes once the timelapse does
  if(timelapseOpen() && id == _timelapse.tabId) {
    activateTab(index);
    auto closeAfter = [this, id] { closeTab(id); };
    if(_timelapse.exporting) {
      _timelapse.stopFor = ETimelapseStop::CloseTab;
      _timelapse.after = closeAfter;
      return;
    }
    askStopTimelapse(ETimelapseStop::CloseTab, closeAfter);
    return;
  }
  if(!tabDoc(index).modified()) {
    removeTab(id);
    return;
  }
  activateTab(index);
  confirmDiscard([this, id] { removeTab(id); });
}

void App::removeTab(uint64_t id) {
  int index = tabIndex(id);
  if(index < 0) return;
  // Its autosave copy goes with it (the worker may be writing it right now)
  if(_autosaveThread.joinable()) _autosaveThread.join();
  removeRecovery(id);
  bool wasActive = index == _activeTab;
  if(wasActive) {
    commitTool();
    _doc.reset();
  }
  _tabs.erase(_tabs.begin() + index);
  if(_tabs.empty()) {
    // There is always an image: the last tab closed leaves a new blank one
    _activeTab = 0;
    setDocument(Document::blank(_cfg.newW, _cfg.newH, WHITE));
    return;
  }
  if(wasActive) {
    int next = std::min(index, int(_tabs.size()) - 1);
    unparkTab(next);
    return;
  }
  if(index < _activeTab) _activeTab--;
}

// Quitting asks about each changed image in turn; Cancel on any of them keeps David open
void App::requestQuit() {
  commitTool();
  // A timelapse: the Timelapse window first; quitting goes on once the timelapse is closed (a save still
  // writing closes it when done)
  if(timelapseOpen()) {
    auto quitAfter = [this] { requestQuit(); };
    if(_timelapse.exporting) {
      _timelapse.stopFor = ETimelapseStop::Quit;
      _timelapse.after = quitAfter;
      return;
    }
    askStopTimelapse(ETimelapseStop::Quit, quitAfter);
    return;
  }
  // A save still writing: quit once it is done, so the question below sees the image as saved
  if(_saveRunning) {
    _quitAfterSave = true;
    return;
  }
  _quitAnswered.clear();
  quitNext();
}

void App::quitNext() {
  for(int i = 0; i < int(_tabs.size()); i++) {
    uint64_t id = _tabs[i].id;
    if(!tabDoc(i).modified() || _quitAnswered.count(id)) continue;
    activateTab(i);
    confirmDiscard([this, id] {
      _quitAnswered.insert(id);
      quitNext();
    }, true);
    return;
  }
  _running = false;
}
#pragma endregion

#pragma region [ Tab strip ]
// The open images along the top of the canvas, drawn behind the floating windows; its height is kept for the
// canvas, which starts right below the tabs
void App::drawTabBar(ImGuiDockNode* central) {
  float top = 4 * _dpi;
  float height = top + ImGui::GetFrameHeight();
  _tabBarHeight = height;
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollWithMouse |
                           ImGuiWindowFlags_NoNav;
  ImGui::SetNextWindowPos(central->Pos);
  ImGui::SetNextWindowSize({ central->Size.x, height });
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 4 * _dpi, top });
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
  // The strip is shorter than ImGui's smallest window: without this it grew, leaving a band above the canvas
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, { 1, 1 });
  ImGui::PushStyleColor(ImGuiCol_WindowBg, _theme.header);
  int clicked = -1;
  uint64_t closing = 0;
  if(ImGui::Begin("##doctabs", nullptr, flags)) {
    ImGuiTabBarFlags barFlags = ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_NoTooltip;
    if(ImGui::BeginTabBar("##docs", barFlags)) {
      for(int i = 0; i < int(_tabs.size()); i++) {
        uint64_t id = _tabs[i].id;
        const Document& d = tabDoc(i);
        std::string label = tabName(i) + (d.modified() ? " *" : "") + "###tab" + std::to_string(id);
        ImGuiTabItemFlags itemFlags = id == _selectTabId ? ImGuiTabItemFlags_SetSelected : 0;
        bool open = true;
        bool selected = ImGui::BeginTabItem(label.c_str(), &open, itemFlags);
        if(!d.path.empty()) ImGui::SetItemTooltip("%s", d.path.c_str());
        if(selected) {
          // A tab picked by code shows a frame later; until then the old selection isn't a click
          if(id == _selectTabId) _selectTabId = 0;
          else if(!_selectTabId && i != _activeTab) clicked = i;
          ImGui::EndTabItem();
        }
        if(!open) closing = id;
      }
      ImGui::EndTabBar();
    }
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
  if(clicked >= 0) activateTab(clicked);
  if(closing) closeTab(closing);
}
#pragma endregion

}
