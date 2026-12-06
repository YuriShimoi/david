#include "platform/Instance.h"
#ifdef _WIN32
#include <windows.h>
#include <atomic>
#include <thread>
#endif

namespace david::platform {

#ifdef _WIN32
#pragma region [ Windows ]
namespace {
const DWORD PIPE_BUFFER = 64 * 1024;
const DWORD CONNECT_WAIT_MS = 2000;

std::thread s_listener;
std::atomic<bool> s_stopping = false;
std::string s_channel;

// One pipe per user, so another account's David on the same machine stays apart
std::wstring pipeName(const std::string& channel) {
  wchar_t user[256] = L"user";
  DWORD size = 256;
  GetUserNameW(user, &size);
  std::wstring name = std::wstring(L"\\\\.\\pipe\\david-files-") + user;
  if(!channel.empty()) name += L"-" + std::wstring(channel.begin(), channel.end());
  return name;
}

std::string readAll(HANDLE pipe) {
  std::string text;
  char chunk[4096];
  DWORD got = 0;
  while(ReadFile(pipe, chunk, sizeof chunk, &got, nullptr) && got > 0) text.append(chunk, got);
  return text;
}

// Lines of the message, one file each
void eachLine(const std::string& text, const std::function<void(const std::string&)>& onFile) {
  size_t start = 0;
  while(start < text.size()) {
    size_t end = text.find('\n', start);
    if(end == std::string::npos) end = text.size();
    std::string line = text.substr(start, end - start);
    if(!line.empty()) onFile(line);
    start = end + 1;
  }
}

HANDLE createPipe(const std::string& channel, bool first) {
  DWORD openMode = PIPE_ACCESS_INBOUND | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
  DWORD pipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
  return CreateNamedPipeW(pipeName(channel).c_str(), openMode, pipeMode, PIPE_UNLIMITED_INSTANCES, 0, PIPE_BUFFER, 0,
                          nullptr);
}

void listen(HANDLE pipe, std::function<void(const std::string&)> onFile) {
  while(!s_stopping) {
    bool connected = ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
    if(connected && !s_stopping) eachLine(readAll(pipe), onFile);
    DisconnectNamedPipe(pipe);
  }
  CloseHandle(pipe);
}
}

bool sendToRunning(const std::string& channel, const std::vector<std::string>& files) {
  std::wstring name = pipeName(channel);
  if(!WaitNamedPipeW(name.c_str(), CONNECT_WAIT_MS)) return false;
  HANDLE pipe = CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if(pipe == INVALID_HANDLE_VALUE) return false;
  std::string text;
  for(const std::string& f : files) text += f + "\n";
  // The running David may bring its window to the front (Windows only lets the foreground process grant that)
  AllowSetForegroundWindow(ASFW_ANY);
  DWORD written = 0;
  bool ok = WriteFile(pipe, text.data(), DWORD(text.size()), &written, nullptr) && written == text.size();
  CloseHandle(pipe);
  return ok;
}

bool listenForFiles(const std::string& channel, std::function<void(const std::string&)> onFile) {
  HANDLE pipe = createPipe(channel, true);
  if(pipe == INVALID_HANDLE_VALUE) return false;
  s_channel = channel;
  s_stopping = false;
  s_listener = std::thread(listen, pipe, std::move(onFile));
  return true;
}

void stopListening() {
  if(!s_listener.joinable()) return;
  s_stopping = true;
  // An empty message wakes the listener from its wait
  sendToRunning(s_channel, {});
  s_listener.join();
}
#pragma endregion
#else
bool sendToRunning(const std::string&, const std::vector<std::string>&) {
  return false;
}

bool listenForFiles(const std::string&, std::function<void(const std::string&)>) {
  return false;
}

void stopListening() {}
#endif

}
