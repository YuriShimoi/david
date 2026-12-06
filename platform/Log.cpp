#include "platform/Log.h"
#include "core/io/Png.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

namespace david::log {

namespace {
namespace fs = std::filesystem;

const int KEEP_LOGS = 10;
const int KEEP_REPORTS = 10;
const int KEEP_DUMPS = 5;
const size_t MAX_BYTES = 8 * 1024 * 1024;  // past this only the in-memory lines keep going
const int RECENT = 64;
const int LINE = 256;

std::mutex s_lock;
std::ofstream s_out;
std::string s_folder;
std::string s_file;
std::string s_mark;
std::string s_unfinished;
size_t s_written = 0;
bool s_full = false;

char s_recent[RECENT][LINE] = {};
int s_recentNext = 0;
int s_recentCount = 0;

int processId() {
#ifdef _WIN32
  return int(GetCurrentProcessId());
#else
  return int(getpid());
#endif
}

bool processAlive(int pid) {
#ifdef _WIN32
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
  if(!h) return false;
  DWORD code = 0;
  bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
#else
  return kill(pid, 0) == 0;
#endif
}

std::tm localNow(int* millis) {
  auto now = std::chrono::system_clock::now();
  std::time_t t = std::chrono::system_clock::to_time_t(now);
  auto sinceEpoch = now.time_since_epoch();
  *millis = int(std::chrono::duration_cast<std::chrono::milliseconds>(sinceEpoch).count() % 1000);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  return tm;
}

// Deletes the oldest files named prefix*ext beyond keep (names sort by their timestamp)
void prune(const std::string& prefix, const std::string& ext, int keep) {
  std::vector<fs::path> found;
  std::error_code ec;
  for(auto& entry : fs::directory_iterator(pathFromUtf8(s_folder), ec)) {
    std::string name = pathToUtf8(entry.path().filename());
    bool match = name.rfind(prefix, 0) == 0 && pathToUtf8(entry.path().extension()) == ext;
    if(match) found.push_back(entry.path());
  }
  std::sort(found.begin(), found.end());
  int extra = int(found.size()) - keep;
  for(int i = 0; i < extra; i++) fs::remove(found[i], ec);
}

// Running marks of sessions that are gone: their log never got a clean end
void findUnfinished() {
  std::error_code ec;
  for(auto& entry : fs::directory_iterator(pathFromUtf8(s_folder), ec)) {
    std::string name = pathToUtf8(entry.path().filename());
    if(name.rfind("running-", 0) != 0) continue;
    int pid = std::atoi(name.c_str() + std::strlen("running-"));
    if(processAlive(pid)) continue;
    std::ifstream in(entry.path());
    std::string logName;
    std::getline(in, logName);
    in.close();
    fs::remove(entry.path(), ec);
    if(!logName.empty()) s_unfinished = logName;
  }
}

void remember(const char* line) {
  std::snprintf(s_recent[s_recentNext], LINE, "%s", line);
  s_recentNext = (s_recentNext + 1) % RECENT;
  s_recentCount = std::min(s_recentCount + 1, RECENT);
}

void write(const char* level, const std::string& text) {
  int millis = 0;
  std::tm tm = localNow(&millis);
  char stamp[32];
  std::snprintf(stamp, sizeof stamp, "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, millis);
  std::string line = std::string(stamp) + " " + level + " " + text;
  std::lock_guard<std::mutex> guard(s_lock);
  remember(line.c_str());
  if(!s_out.is_open() || s_full) return;
  if(s_written + line.size() > MAX_BYTES) {
    s_out << stamp << " warn  log full, later lines are not written\n";
    s_out.flush();
    s_full = true;
    return;
  }
  s_out << line << "\n";
  s_out.flush();
  s_written += line.size() + 1;
}
}

void start(const std::string& folder) {
  s_folder = folder;
#ifdef _WIN32
  std::replace(s_folder.begin(), s_folder.end(), '/', '\\');
#endif
  std::error_code ec;
  fs::create_directories(pathFromUtf8(s_folder), ec);
  findUnfinished();
  int millis = 0;
  std::tm tm = localNow(&millis);
  char name[64];
  std::snprintf(name, sizeof name, "david-%04d%02d%02d-%02d%02d%02d.log", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec);
  s_file = s_folder + name;
  s_out.open(pathFromUtf8(s_file), std::ios::app);
  s_mark = s_folder + "running-" + std::to_string(processId()) + ".txt";
  std::ofstream(pathFromUtf8(s_mark)) << name << "\n";
  prune("david-", ".log", KEEP_LOGS);
  prune("crash-", ".txt", KEEP_REPORTS);
  prune("crash-", ".dmp", KEEP_DUMPS);
  char date[32];
  std::snprintf(date, sizeof date, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
  info(std::string("session start ") + date);
  if(!s_unfinished.empty()) warn("the session in " + s_unfinished + " ended without a clean exit");
}

void stop() {
  info("clean exit");
  std::lock_guard<std::mutex> guard(s_lock);
  s_out.close();
  std::error_code ec;
  fs::remove(pathFromUtf8(s_mark), ec);
}

void info(const std::string& text) { write("info ", text); }
void warn(const std::string& text) { write("warn ", text); }
void error(const std::string& text) { write("ERROR", text); }

std::string folder() { return s_folder; }
std::string file() { return s_file; }
std::string unfinishedSession() { return s_unfinished; }

bool running(const std::string& logName) {
  // Marks of sessions that are gone were cleared at start, so a mark found now belongs to a live one
  std::error_code ec;
  for(auto& entry : fs::directory_iterator(pathFromUtf8(s_folder), ec)) {
    std::string name = pathToUtf8(entry.path().filename());
    if(name.rfind("running-", 0) != 0) continue;
    std::ifstream in(entry.path());
    std::string owner;
    std::getline(in, owner);
    if(owner == logName) return true;
  }
  return false;
}

int recentCount() { return s_recentCount; }

const char* recentLine(int index) {
  int oldest = (s_recentNext - s_recentCount + RECENT) % RECENT;
  return s_recent[(oldest + index) % RECENT];
}

}
