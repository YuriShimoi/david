// Timelapse: one image's steps recorded while it is on; paused, it is saved as an animation
#include "app/App.h"
#include "core/io/Anim.h"
#include "core/io/Png.h"
#include "core/io/Video.h"
#include "platform/Log.h"
#include "platform/Paths.h"
#include "ui/I18n.h"
#include "ui/Icons.h"
#include "ui/Widgets.h"
#include <imgui.h>
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;

namespace david {

#pragma region [ Recording ]
void App::startTimelapse() {
  if(timelapseOpen()) return;
  std::string folder = paths::configDir() + "timelapse/";
  std::error_code ec;
  fs::create_directories(pathFromUtf8(folder), ec);
  uint64_t tabId = _tabs[_activeTab].id;
  std::string name = "recording-" + std::to_string(std::time(nullptr)) + "-" + std::to_string(tabId) + ".dtl";
  auto recorder = std::make_unique<timelapse::Recorder>();
  std::string err;
  if(!recorder->start(folder + name, err)) {
    _error = err;
    _popup = "error";
    return;
  }
  _timelapse.recorder = std::move(recorder);
  _timelapse.paused = false;
  _timelapse.recording = folder + name;
  _timelapse.tabId = tabId;
  _timelapse.state = _doc->history.state();
  _timelapse.steps = 0;
  _timelapse.wholeCanvas = _cfg.timelapseCanvas;
  _timelapse.maxW = 0;
  _timelapse.maxH = 0;
  _timelapse.saved = false;
  _timelapse.savedTo.clear();
  _timelapse.exportError.clear();
  log::info("timelapse: recording to " + _timelapse.recording);
  // The image as it is now is the first frame
  captureTimelapse();
}

void App::captureTimelapse() {
  int w = _doc->width();
  int h = _doc->height();
  _timelapse.maxW = std::max(_timelapse.maxW, w);
  _timelapse.maxH = std::max(_timelapse.maxH, h);
  std::vector<uint32_t> image = flattenPixels(*_doc);
  if(!_timelapse.wholeCanvas) {
    const CanvasView& v = _nav.view;
    double cx = v.originX + v.vpW / 2.0 / v.zoom;
    double cy = v.originY + v.vpH / 2.0 / v.zoom;
    image = timelapse::viewPixels(image, w, h, cx, cy, v.zoom);
  }
  _timelapse.recorder->add(std::move(image), w, h);
}

void App::tickTimelapse() {
  bool exportEnded = _timelapse.exportThread.joinable() && !_timelapse.exporting;
  if(exportEnded) {
    _timelapse.exportThread.join();
    if(_timelapse.exportOk) {
      _timelapse.saved = true;
      _timelapse.savedTo = _timelapse.exportPath;
    }
    // Saved while closing the image or David: the timelapse ends and the closing goes on
    bool closing = _timelapse.stopFor != ETimelapseStop::Option;
    if(_timelapse.exportOk && closing) closeTimelapse();
    else _popup = "###tlpanel";
    return;
  }
  if(!recordingTimelapse()) return;
  // Steps happen only on the image in front
  if(tabIndex(_timelapse.tabId) != _activeTab) return;
  uint64_t state = _doc->history.state();
  if(state == _timelapse.state) return;
  _timelapse.state = state;
  _timelapse.steps++;
  if(_timelapse.steps % _cfg.timelapseEvery != 0) return;
  captureTimelapse();
}

void App::pauseTimelapse() {
  if(!recordingTimelapse()) return;
  // The steps since the last kept one (recording every N steps)
  if(tabIndex(_timelapse.tabId) == _activeTab) captureTimelapse();
  _timelapse.recorder->stop();
  _timelapse.paused = true;
  if(_timelapse.recorder->failed()) {
    _timelapse.exportError = tr("Some steps couldn't be written to the recording (is the disk full?)");
  }
  log::info("timelapse: paused");
}

void App::resumeTimelapse() {
  if(!timelapsePaused()) return;
  int index = tabIndex(_timelapse.tabId);
  if(index < 0) return;
  activateTab(index);
  std::string err;
  if(!_timelapse.recorder->resume(_timelapse.recording, err)) {
    _error = err;
    _popup = "error";
    return;
  }
  _timelapse.paused = false;
  _timelapse.state = _doc->history.state();
  _timelapse.exportError.clear();
  log::info("timelapse: resumed");
  // What changed while paused shows up as one step
  captureTimelapse();
}

void App::askStopTimelapse(ETimelapseStop why, std::function<void()> after) {
  _timelapse.stopFor = why;
  _timelapse.after = std::move(after);
  _timelapse.confirmClose = false;
  bool pauseFirst = why == ETimelapseStop::Option && recordingTimelapse();
  _popup = pauseFirst ? "###tlstop" : "###tlpanel";
}

void App::exportTimelapse(const std::string& path) {
  timelapse::ExportOptions options;
  options.format = timelapse::EFormat(_cfg.timelapseFormat);
  options.frameMs = _cfg.timelapseFrameMs;
  options.holdMs = _cfg.timelapseHoldMs;
  options.scalePercent = _cfg.timelapseScale;
  options.resample = EResample(_cfg.timelapseResample);
  std::string out = path;
  if(!pathFromUtf8(out).has_extension()) out += timelapse::extension(options.format);
  _timelapse.exporting = true;
  _timelapse.progress = 0;
  _timelapse.exportStart = SDL_GetTicks();
  _timelapse.exportPath = out;
  _timelapse.exportError.clear();
  std::string recording = _timelapse.recording;
  _timelapse.exportThread = std::thread([this, recording, out, options] {
    std::string err;
    bool ok = timelapse::exportFile(recording, out, options, _timelapse.progress, err);
    _timelapse.exportOk = ok;
    _timelapse.exportError = err;
    _timelapse.exporting = false;
  });
  log::info("timelapse: saving " + out);
}

void App::closeTimelapse() {
  if(!timelapseOpen()) return;
  if(recordingTimelapse()) _timelapse.recorder->stop();
  _timelapse.recorder.reset();
  _timelapse.paused = false;
  std::error_code ec;
  fs::remove(pathFromUtf8(_timelapse.recording), ec);
  _timelapse.recording.clear();
  _timelapse.exportError.clear();
  _timelapse.confirmClose = false;
  _timelapse.stopFor = ETimelapseStop::Option;
  log::info("timelapse: closed");
  auto after = std::move(_timelapse.after);
  _timelapse.after = nullptr;
  if(after) after();
}
#pragma endregion

#pragma region [ Dialogs ]
namespace {
// 12 s under a minute, 2:05 past it
std::string timeLeftText(int seconds) {
  char text[32];
  if(seconds < 60) std::snprintf(text, sizeof text, "%d s", seconds);
  else std::snprintf(text, sizeof text, "%d:%02d", seconds / 60, seconds % 60);
  return text;
}

// 4.2 s under a minute, 2:05 past it
std::string lengthText(int ms) {
  char text[32];
  if(ms < 60000) {
    std::snprintf(text, sizeof text, "%.1f s", ms / 1000.0);
    return text;
  }
  int seconds = ms / 1000;
  std::snprintf(text, sizeof text, "%d:%02d", seconds / 60, seconds % 60);
  return text;
}

bool enterPressed() {
  return ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
}

void alignButtons(float width, int count) {
  float spacing = ImGui::GetStyle().ItemSpacing.x;
  float all = width * count + spacing * (count - 1);
  float x = ImGui::GetWindowContentRegionMax().x - all;
  ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), x));
}

// A square button with a minus or a plus drawn as lines (Font Awesome's plus is the text font's "+")
bool stepButton(const char* id, bool plus, float size, float dpi) {
  bool pressed = ui::iconButton(id, "", { size, size });
  ImVec2 a = ImGui::GetItemRectMin();
  ImVec2 b = ImGui::GetItemRectMax();
  ImVec2 c = { std::round((a.x + b.x) / 2), std::round((a.y + b.y) / 2) };
  float arm = std::round(size * 0.22f);
  float thick = std::max(1.f, std::round(1.5f * dpi));
  ImU32 col = ImGui::GetColorU32(ImGui::GetItemFlags() & ImGuiItemFlags_Disabled ? ImGuiCol_TextDisabled : ImGuiCol_Text);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddLine({ c.x - arm, c.y }, { c.x + arm, c.y }, col, thick);
  if(plus) dl->AddLine({ c.x, c.y - arm }, { c.x, c.y + arm }, col, thick);
  return pressed;
}

// Deleting the recording is the red button, and Enter never triggers it
bool redButton(const char* label, float width, ImVec4 red) {
  ImGui::PushStyleColor(ImGuiCol_Button, red);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, red);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, red);
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
  bool pressed = ui::button(label, { width, 0 });
  ImGui::PopStyleColor(4);
  return pressed;
}
}

void App::drawTimelapseDialogs() {
  ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
  ImVec2 center = ImGui::GetMainViewport()->GetCenter();
  float labelW = 150 * _dpi;
  float fieldW = 110 * _dpi;
  float bw = 140 * _dpi;

  ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, { 0.5f, 0.5f });
  std::string startTitle = std::string(ICON_FA_VIDEO "  ") + tr("Record Timelapse") + "###tlstart";
  bool startOpen = true;
  if(ImGui::BeginPopupModal(startTitle.c_str(), &startOpen, flags)) {
    pushFieldColors();
    ImGui::Spacing();
    ImGui::Text("%s \"%s\"", tr("Records every change to"), tabName(_activeTab).c_str());
    ImGui::TextDisabled("%s", tr("Undo and redo are recorded too. The animation has the canvas size."));
    ImGui::TextDisabled("%s", tr("Pick this option again to pause it, then save, resume or close it."));
    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("Record every"));
    ImGui::SameLine(labelW);
    ImGui::SetNextItemWidth(fieldW);
    ImGui::InputInt("##every", &_cfg.timelapseEvery);
    _cfg.timelapseEvery = std::clamp(_cfg.timelapseEvery, 1, 1000);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tr("steps"));
    ImGui::Checkbox(tr("Keep entire canvas"), &_cfg.timelapseCanvas);
    ImGui::SetItemTooltip("%s", tr("On: every frame shows the whole canvas. Off: frames show your view as you zoom and move, at the canvas size."));
    ImGui::PopStyleColor(3);
    ImGui::Spacing();
    ImGui::Spacing();
    alignButtons(bw, 2);
    bool cancel = ui::dialogButton(tr("Cancel"), false, bw) || ImGui::IsKeyPressed(ImGuiKey_Escape) || !startOpen;
    ImGui::SameLine();
    bool start = ui::dialogButton(tr("Start recording"), true, bw) || enterPressed();
    if(start) startTimelapse();
    if(start || cancel) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, { 0.5f, 0.5f });
  std::string pauseTitle = std::string(ICON_FA_VIDEO "  ") + tr("Pause Timelapse") + "###tlstop";
  bool pauseOpen = true;
  if(ImGui::BeginPopupModal(pauseTitle.c_str(), &pauseOpen, flags)) {
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Pause the timelapse recording?"));
    ImGui::TextDisabled("%d %s", timelapseFrames(), tr("frames recorded so far"));
    ImGui::TextDisabled("%s", tr("While paused you can save it, resume it or close it."));
    ImGui::Spacing();
    ImGui::Spacing();
    alignButtons(bw, 2);
    bool keep = ui::dialogButton(tr("Keep recording"), false, bw) || ImGui::IsKeyPressed(ImGuiKey_Escape) || !pauseOpen;
    ImGui::SameLine();
    bool pause = ui::dialogButton(tr("Pause"), true, bw) || enterPressed();
    if(pause) {
      pauseTimelapse();
      _popup = "###tlpanel";
    }
    if(pause || keep) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  drawTimelapseWindow();
}

int App::timelapseFrames() const {
  return _timelapse.recorder ? _timelapse.recorder->steps() : 0;
}

// The paused timelapse: its file options, then save (again, in any format), continue or close. Closing the
// image or David shows it without Continue.
void App::drawTimelapseWindow() {
  ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, { 0.5f, 0.5f });
  std::string title = std::string(ICON_FA_VIDEO "  ") + tr("Timelapse") + "###tlpanel";
  bool open = true;
  if(!ImGui::BeginPopupModal(title.c_str(), &open, flags)) return;
  if(!timelapseOpen()) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  bool closing = _timelapse.stopFor != ETimelapseStop::Option;
  int index = tabIndex(_timelapse.tabId);
  std::string name = index >= 0 ? tabName(index) : "";

  // The state, centered in the accent color
  const char* why = tr("The timelapse is paused.");
  if(_timelapse.stopFor == ETimelapseStop::Quit) why = tr("Closing David ends the timelapse.");
  if(_timelapse.stopFor == ETimelapseStop::CloseTab) why = tr("Closing this image ends the timelapse.");
  float whyW = ImGui::CalcTextSize(why).x;
  ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), (ImGui::GetWindowWidth() - whyW) / 2));
  ImGui::TextColored(_theme.accent, "%s", why);
  ImGui::Spacing();
  ImGui::TextDisabled("\"%s\"  ·  %d %s", name.c_str(), timelapseFrames(), tr("frames recorded"));
  if(_timelapse.saved) ImGui::TextDisabled("%s %s", tr("Saved to"), _timelapse.savedTo.c_str());
  if(!_timelapse.exportError.empty()) ImGui::TextColored(_theme.bad, "%s", _timelapse.exportError.c_str());
  ImGui::Spacing();

  if(_timelapse.confirmClose) {
    drawTimelapseCloseConfirm(open);
    ImGui::EndPopup();
    return;
  }

  // Labels, then the fields: the file type, and the times as [-] [100 ms] [+]
  const ImGuiStyle& st = ImGui::GetStyle();
  float labelW = 140 * _dpi;
  float gap = 2 * _dpi;
  float stepW = ImGui::GetFrameHeight();
  const char* formats[] = {
    tr("Animated WebP (lossless)"),
    tr("APNG (lossless)"),
    tr("GIF (256 colors)"),
    tr("MP4 video (not lossless)"),
  };
  // MP4 needs the system's video encoder
  int formatCount = mp4::available() ? 4 : 3;
  _cfg.timelapseFormat = std::clamp(_cfg.timelapseFormat, 0, formatCount - 1);
  // As wide as the longest file type in its box, and room for "60000 ms" between the step buttons
  const char* resamplings[] = { tr("Best quality"), tr("Bicubic"), tr("Bilinear"), tr("Nearest neighbor"), tr("Supersampling") };
  int resamplingCount = int(EResample::COUNT);
  float longest = 0;
  for(int i = 0; i < formatCount; i++) longest = std::max(longest, ImGui::CalcTextSize(formats[i]).x);
  for(int i = 0; i < resamplingCount; i++) longest = std::max(longest, ImGui::CalcTextSize(resamplings[i]).x);
  float comboW = longest + ImGui::GetFrameHeight() + st.FramePadding.x * 3;
  float numbersW = stepW * 2 + gap * 2 + ImGui::CalcTextSize("60000 ms").x + st.FramePadding.x * 4;
  float fieldsW = std::max(comboW, numbersW);
  float numberW = fieldsW - stepW * 2 - gap * 2;
  float contentW = labelW + fieldsW;
  pushFieldColors();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tr("File type"));
  ImGui::SameLine(labelW);
  ImGui::SetNextItemWidth(fieldsW);
  ui::combo("##format", &_cfg.timelapseFormat, formats, formatCount);
  ImGui::SetItemTooltip("%s", tr("WebP and APNG keep every pixel; APNG also holds images over 16383 pixels a side. GIF keeps 256 colors. MP4 plays almost anywhere, but isn't lossless and shows transparency as white."));
  stepField("##frameMs", tr("Frame time"), _cfg.timelapseFrameMs, 10, 10, 10000, labelW, numberW, "%d ms");
  stepField("##holdMs", tr("Hold the last frame"), _cfg.timelapseHoldMs, 100, 0, 60000, labelW, numberW, "%d ms");
  // The scale keeps the image's ratio; the size it gives shows under it
  stepField("##scale", tr("Scale"), _cfg.timelapseScale, 25, 1, 1000, labelW, numberW, "%d %%");
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tr("Resampling"));
  ImGui::SameLine(labelW);
  ImGui::SetNextItemWidth(fieldsW);
  ui::combo("##resample", &_cfg.timelapseResample, resamplings, resamplingCount);
  ImGui::SetItemTooltip("%s", tr("Nearest neighbor keeps pixel art sharp; the others smooth the pixels."));
  ImGui::PopStyleColor(3);
  drawTimelapseSize(labelW);
  // How long the animation plays
  int lengthMs = timelapseFrames() * _cfg.timelapseFrameMs + _cfg.timelapseHoldMs;
  ImGui::TextUnformatted(tr("Length"));
  ImGui::SameLine(labelW);
  ImGui::TextUnformatted(lengthText(lengthMs).c_str());
  ImGui::Spacing();
  ImGui::Spacing();

  // Continue and Save side by side, Close under them, all as wide as the fields
  bool canContinue = !closing && index >= 0;
  float halfW = (contentW - st.ItemSpacing.x) / 2;
  bool resume = false;
  if(canContinue) {
    resume = ui::dialogButton(tr("Continue"), false, halfW);
    ImGui::SameLine();
  }
  bool save = ui::dialogButton(tr("Save..."), true, canContinue ? halfW : contentW) || enterPressed();
  bool close = redButton(tr("Close and Delete"), contentW, _theme.bad);
  ImGui::SetItemTooltip("%s", tr("Ends the timelapse and deletes its recording"));
  // The X or Escape: stays paused; when closing the image or David, that closing is called off
  bool dismiss = !open || ImGui::IsKeyPressed(ImGuiKey_Escape);

  if(close && !_timelapse.saved) _timelapse.confirmClose = true;
  if(close && _timelapse.saved) {
    ImGui::CloseCurrentPopup();
    closeTimelapse();
  }
  if(resume) {
    ImGui::CloseCurrentPopup();
    resumeTimelapse();
  }
  if(save) {
    ImGui::CloseCurrentPopup();
    pauseTimelapse();
    showTimelapseSaveDialog();
  }
  if(dismiss && !close && !resume && !save) {
    ImGui::CloseCurrentPopup();
    _timelapse.after = nullptr;
    _timelapse.stopFor = ETimelapseStop::Option;
  }
  ImGui::EndPopup();
}

// Asked before deleting a recording never saved; the buttons sit under the question, as wide as it needs
void App::drawTimelapseCloseConfirm(bool open) {
  float bw = 120 * _dpi;
  const char* question = tr("It was never saved. Delete the recording?");
  ImGui::TextUnformatted(question);
  ImGui::Spacing();
  ImGui::Spacing();
  float spacing = ImGui::GetStyle().ItemSpacing.x;
  float buttonsW = bw * 2 + spacing;
  float questionW = ImGui::CalcTextSize(question).x;
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, questionW - buttonsW));
  bool back = ui::dialogButton(tr("Back"), false, bw) || ImGui::IsKeyPressed(ImGuiKey_Escape);
  ImGui::SameLine();
  bool remove = redButton(tr("Delete"), bw, _theme.bad);
  // The X keeps the timelapse, like Back
  if(back || !open) _timelapse.confirmClose = false;
  if(remove) {
    ImGui::CloseCurrentPopup();
    closeTimelapse();
  }
}

// One "label  [-] [value] [+]" row, the unit inside the field (format); the buttons step the value and
// repeat while held
void App::stepField(const char* id, const char* label, int& value, int step, int lo, int hi, float labelW, float numberW,
                    const char* format) {
  float gap = 2 * _dpi;
  float s = ImGui::GetFrameHeight();
  ImGui::PushID(id);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(label);
  ImGui::SameLine(labelW);
  ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
  if(stepButton("##less", false, s, _dpi)) value -= step;
  ImGui::SameLine(0, gap);
  ImGui::SetNextItemWidth(numberW);
  ImGui::InputScalar("##value", ImGuiDataType_S32, &value, nullptr, nullptr, format);
  ImGui::SameLine(0, gap);
  if(stepButton("##more", true, s, _dpi)) value += step;
  ImGui::PopItemFlag();
  value = std::clamp(value, lo, hi);
  ImGui::PopID();
}

// The animation's size after scaling, and a warning when the picked file type can't hold it
void App::drawTimelapseSize(float labelW) {
  int outW = 0;
  int outH = 0;
  timelapse::scaledSize(_timelapse.maxW, _timelapse.maxH, _cfg.timelapseScale, outW, outH);
  ImGui::TextUnformatted(tr("Size"));
  ImGui::SameLine(labelW);
  ImGui::Text("%d × %d px", outW, outH);
  auto format = timelapse::EFormat(_cfg.timelapseFormat);
  bool webpTooBig = outW > webpanim::MAX_SIDE || outH > webpanim::MAX_SIDE;
  bool mp4TooBig = outW > mp4::MAX_WIDTH || outH > mp4::MAX_HEIGHT;
  const char* warning = nullptr;
  if(format == timelapse::EFormat::WebP && webpTooBig) warning = tr("Too big for WebP (16383 px a side at most)");
  if(format == timelapse::EFormat::Mp4 && mp4TooBig) warning = tr("Too big for MP4 (4096 × 2304 px at most)");
  if(!warning) return;
  ImGui::SetCursorPosX(labelW);
  ImGui::TextColored(_theme.bad, "%s", warning);
}

// At the middle of the status bar, in the accent color: "Recording" or "Timelapse paused" (a click opens its
// options), or the save's progress
void App::drawTimelapseStatus() {
  bool exporting = _timelapse.exporting;
  if(!timelapseOpen() && !exporting) return;
  std::string text = std::string(ICON_FA_CIRCLE "  ") + tr("Recording");
  if(timelapsePaused()) text = std::string(ICON_FA_PAUSE "  ") + tr("Timelapse paused");
  if(exporting) {
    float done = _timelapse.progress;
    int percent = int(done * 100);
    text = std::string(ICON_FA_VIDEO "  ") + tr("Saving timelapse") + " " + std::to_string(percent) + "%";
    // Time left, from the pace so far, once there is a pace to go by
    float elapsed = float(SDL_GetTicks() - _timelapse.exportStart) / 1000.f;
    bool paced = done >= 0.05f && elapsed >= 1;
    if(paced) {
      int left = int(std::ceil(elapsed * (1 - done) / done));
      char leftText[64];
      std::snprintf(leftText, sizeof leftText, tr("about %s left"), timeLeftText(left).c_str());
      text += std::string("  ·  ") + leftText;
    }
  }
  float width = ImGui::CalcTextSize(text.c_str()).x;
  float middle = (ImGui::GetWindowWidth() - width) / 2;
  float leftEnd = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + 24 * _dpi;
  ImGui::SameLine(std::max(middle, leftEnd));
  ImGui::TextColored(_theme.accent, "%s", text.c_str());
  if(exporting) return;
  int index = tabIndex(_timelapse.tabId);
  std::string name = index >= 0 ? tabName(index) : "";
  const char* what = timelapsePaused() ? tr("Timelapse paused:") : tr("Recording a timelapse of");
  const char* click = timelapsePaused() ? tr("click for options") : tr("click to pause");
  ImGui::SetItemTooltip("%s \"%s\" (%s)", what, name.c_str(), click);
  if(ImGui::IsItemClicked()) askStopTimelapse(ETimelapseStop::Option, nullptr);
}
#pragma endregion

}
