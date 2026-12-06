#include "platform/Crash.h"
#include "platform/Log.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <ctime>
#include <exception>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#pragma comment(lib, "dbghelp.lib")
#else
#include <execinfo.h>
#include <fcntl.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

#ifdef NDEBUG
#define DAVID_BUILD "release"
#else
#define DAVID_BUILD "debug"
#endif

namespace david::crash {

namespace {
const int STATE_SIZE = 512;
const int REASON_SIZE = 512;
const uint64_t SLOW_MS = 2000;        // work this long is logged when it ends
const uint64_t HANG_MS = 5000;        // Windows greys the window out as "Not Responding" at about this point
const uint64_t MEMORY_STEP_MB = 512;  // memory use is logged each time it grows by this much
const int MAX_FRAMES = 64;

std::string s_folder;
char s_state[2][STATE_SIZE] = {};
std::atomic<int> s_stateIndex = 0;
char s_reason[REASON_SIZE] = {};
std::atomic<bool> s_reported = false;

std::atomic<const char*> s_busyWhat = "";
std::atomic<uint64_t> s_busySince = 0;
std::atomic<bool> s_hangLogged = false;
std::atomic<bool> s_stop = false;
std::thread s_watchdog;

uint64_t nowMs() {
  auto sinceStart = std::chrono::steady_clock::now().time_since_epoch();
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(sinceStart).count());
}

const char* currentState() {
  return s_state[s_stateIndex.load()];
}

#pragma region [ Report output ]
// A report goes to a file through the OS (no heap use, so it still works with a broken heap) or to the log
struct Report {
#ifdef _WIN32
  HANDLE file = INVALID_HANDLE_VALUE;
#else
  int file = -1;
#endif
  bool toLog = false;
  std::string logPrefix;

  void line(const char* format, ...) {
    char buf[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buf, sizeof buf, format, args);
    va_end(args);
    if(toLog) {
      log::warn(logPrefix + buf);
      return;
    }
    size_t length = std::strlen(buf);
    buf[std::min(length, sizeof buf - 2)] = '\n';
    size_t total = std::min(length + 1, sizeof buf - 1);
#ifdef _WIN32
    DWORD written = 0;
    WriteFile(file, buf, DWORD(total), &written, nullptr);
#else
    ssize_t written = ::write(file, buf, total);
    (void)written;
#endif
  }
};

// crash-YYYYMMDD-HHMMSS.<ext> in the logs folder
void reportName(char* out, size_t size, const char* ext) {
#ifdef _WIN32
  SYSTEMTIME t;
  GetLocalTime(&t);
  std::snprintf(out, size, "%scrash-%04d%02d%02d-%02d%02d%02d.%s", s_folder.c_str(), t.wYear, t.wMonth, t.wDay, t.wHour,
                t.wMinute, t.wSecond, ext);
#else
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  std::snprintf(out, size, "%scrash-%04d%02d%02d-%02d%02d%02d.%s", s_folder.c_str(), t.tm_year + 1900, t.tm_mon + 1,
                t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, ext);
#endif
}

void writeRecentLines(Report& r) {
  r.line("");
  r.line("last log lines:");
  int count = log::recentCount();
  for(int i = 0; i < count; i++) r.line("  %s", log::recentLine(i));
}
#pragma endregion

#pragma region [ Memory and system ]
void memoryLine(char* out, size_t size) {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof pm;
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
  MEMORYSTATUSEX sys{};
  sys.dwLength = sizeof sys;
  GlobalMemoryStatusEx(&sys);
  const uint64_t MB = 1024 * 1024;
  std::snprintf(out, size, "process %llu MB (peak %llu MB, in RAM %llu MB); system RAM free %llu of %llu MB",
                (unsigned long long)(pm.PrivateUsage / MB), (unsigned long long)(pm.PeakPagefileUsage / MB),
                (unsigned long long)(pm.WorkingSetSize / MB), (unsigned long long)(sys.ullAvailPhys / MB),
                (unsigned long long)(sys.ullTotalPhys / MB));
#else
  // VmRSS and VmHWM from /proc/self/status, read with plain syscalls
  char buf[4096] = {};
  long rssKb = 0;
  long peakKb = 0;
  int fd = open("/proc/self/status", O_RDONLY);
  if(fd >= 0) {
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if(n > 0) {
      if(const char* p = std::strstr(buf, "VmRSS:")) rssKb = std::atol(p + 6);
      if(const char* p = std::strstr(buf, "VmHWM:")) peakKb = std::atol(p + 6);
    }
  }
  struct sysinfo si{};
  sysinfo(&si);
  unsigned long long unit = si.mem_unit;
  unsigned long long freeMb = si.freeram * unit / (1024 * 1024);
  unsigned long long totalMb = si.totalram * unit / (1024 * 1024);
  std::snprintf(out, size, "process %ld MB (peak %ld MB); system RAM free %llu of %llu MB", rssKb / 1024, peakKb / 1024,
                freeMb, totalMb);
#endif
}

uint64_t processMb() {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof pm;
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
  return pm.PrivateUsage / (1024 * 1024);
#else
  char buf[4096] = {};
  int fd = open("/proc/self/status", O_RDONLY);
  if(fd < 0) return 0;
  ssize_t n = read(fd, buf, sizeof buf - 1);
  close(fd);
  const char* p = n > 0 ? std::strstr(buf, "VmRSS:") : nullptr;
  return p ? uint64_t(std::atol(p + 6)) / 1024 : 0;
#endif
}
#pragma endregion

#ifdef _WIN32
#pragma region [ Windows: stacks ]
HANDLE s_mainThread = nullptr;
DWORD s_mainThreadId = 0;
DWORD64 s_mainStackBase = 0;
std::vector<uint8_t> s_stackCopy;  // the main thread's stack, copied while it is briefly paused
DWORD64 s_copyFrom = 0;
DWORD64 s_copyTo = 0;
std::atomic_flag s_symBusy = ATOMIC_FLAG_INIT;  // dbghelp is single-threaded

EXCEPTION_POINTERS* s_exception = nullptr;
DWORD s_crashThreadId = 0;

const char* exceptionName(DWORD code) {
  switch(code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
    case 0xE06D7363: return "C++ exception";
    case 0xE0DA0001: return "fatal error";
    default: return "exception";
  }
}

// One frame: module+offset (enough to look it up later with the matching .pdb), then the name and line when
// the .pdb sits next to the exe
void writeFrame(Report& r, int index, DWORD64 address) {
  HANDLE process = GetCurrentProcess();
  DWORD64 base = SymGetModuleBase64(process, address);
  char module[MAX_PATH] = "?";
  if(base) GetModuleFileNameA(HMODULE(base), module, MAX_PATH);
  const char* slash = std::strrchr(module, '\\');
  const char* moduleName = slash ? slash + 1 : module;
  alignas(SYMBOL_INFO) char symbolBuf[sizeof(SYMBOL_INFO) + 256];
  auto* symbol = reinterpret_cast<SYMBOL_INFO*>(symbolBuf);
  symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
  symbol->MaxNameLen = 255;
  DWORD64 symbolOffset = 0;
  bool hasSymbol = SymFromAddr(process, address, &symbolOffset, symbol);
  IMAGEHLP_LINE64 line{};
  line.SizeOfStruct = sizeof line;
  DWORD lineOffset = 0;
  bool hasLine = SymGetLineFromAddr64(process, address, &lineOffset, &line);
  r.line("  %2d %s+0x%llx  %s  %s:%lu", index, moduleName, (unsigned long long)(address - base),
         hasSymbol ? symbol->Name : "", hasLine ? line.FileName : "", hasLine ? line.LineNumber : 0ul);
}

BOOL CALLBACK readCopiedStack(HANDLE process, DWORD64 address, PVOID buffer, DWORD size, LPDWORD read) {
  bool inCopy = address >= s_copyFrom && address + size <= s_copyTo;
  if(inCopy) {
    std::memcpy(buffer, s_stackCopy.data() + (address - s_copyFrom), size);
    *read = size;
    return TRUE;
  }
  SIZE_T got = 0;
  BOOL ok = ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), buffer, size, &got);
  *read = DWORD(got);
  return ok;
}

void writeStack(Report& r, HANDLE thread, CONTEXT context, PREAD_PROCESS_MEMORY_ROUTINE64 read) {
#if defined(_M_X64)
  while(s_symBusy.test_and_set()) Sleep(1);
  STACKFRAME64 frame{};
  frame.AddrPC.Offset = context.Rip;
  frame.AddrPC.Mode = AddrModeFlat;
  frame.AddrFrame.Offset = context.Rbp;
  frame.AddrFrame.Mode = AddrModeFlat;
  frame.AddrStack.Offset = context.Rsp;
  frame.AddrStack.Mode = AddrModeFlat;
  HANDLE process = GetCurrentProcess();
  for(int i = 0; i < MAX_FRAMES; i++) {
    BOOL walked = StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, read,
                              SymFunctionTableAccess64, SymGetModuleBase64, nullptr);
    if(!walked || !frame.AddrPC.Offset) break;
    writeFrame(r, i, frame.AddrPC.Offset);
  }
  s_symBusy.clear();
#else
  r.line("  (stack walk only on x64)");
#endif
}
#pragma endregion

#pragma region [ Windows: crash ]
// The MSVC C++ exception record (x64): [1] the thrown object, [2] its ThrowInfo, [3] the module base the
// ThrowInfo offsets count from. Its catchable types list the object's class and every base class.
const DWORD CPP_EXCEPTION = 0xE06D7363;

struct CatchableType {
  unsigned properties;
  int typeOffset;
  int memberDisplacement;  // where the base class sits inside the object
  int vbtableDisplacement;
  int vdisplacement;
  int size;
  int copyFunction;
};

struct CatchableTypeArray {
  int count;
  int typeOffsets[1];
};

struct ThrowInfo {
  unsigned attributes;
  int unwind;
  int forwardCompat;
  int catchableTypes;
};

struct TypeDescriptor {
  const void* vftable;
  void* spare;
  char name[1];  // decorated: ".?AVbad_alloc@std@@"
};

// The thrown class's name and, when it is a std::exception, its what()
void describeCppException(Report& r, const EXCEPTION_RECORD& record) {
#if defined(_M_X64)
  const int PARAMETERS = 4;
  if(record.NumberParameters < PARAMETERS) return;
  auto* object = reinterpret_cast<const char*>(record.ExceptionInformation[1]);
  auto* info = reinterpret_cast<const ThrowInfo*>(record.ExceptionInformation[2]);
  auto base = uintptr_t(record.ExceptionInformation[3]);
  if(!object || !info || !base) return;
  auto* types = reinterpret_cast<const CatchableTypeArray*>(base + info->catchableTypes);
  for(int i = 0; i < types->count; i++) {
    auto* type = reinterpret_cast<const CatchableType*>(base + types->typeOffsets[i]);
    auto* descriptor = reinterpret_cast<const TypeDescriptor*>(base + type->typeOffset);
    if(i == 0) {
      char readable[256];
      const DWORD TYPE_NAME_ONLY = 0x2800;  // UNDNAME_32_BIT_DECODE | UNDNAME_TYPE_ONLY
      bool named = UnDecorateSymbolName(descriptor->name + 1, readable, sizeof readable, TYPE_NAME_ONLY);
      r.line("type:   %s", named ? readable : descriptor->name);
    }
    if(std::strcmp(descriptor->name, ".?AVexception@std@@") == 0) {
      auto* e = reinterpret_cast<const std::exception*>(object + type->memberDisplacement);
      r.line("text:   %s", e->what());
      return;
    }
  }
#else
  (void)r;
  (void)record;
#endif
}

void describeException(Report& r, const EXCEPTION_RECORD& record) {
  DWORD code = record.ExceptionCode;
  if(code == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2) {
    const char* how = record.ExceptionInformation[0] == 1 ? "writing" : "reading";
    r.line("what:   %s (0x%08lX) %s 0x%llX", exceptionName(code), code, how,
           (unsigned long long)record.ExceptionInformation[1]);
    return;
  }
  r.line("what:   %s (0x%08lX)", exceptionName(code), code);
  if(code == CPP_EXCEPTION) describeCppException(r, record);
}

void writeMinidump() {
  char path[MAX_PATH * 2];
  reportName(path, sizeof path, "dmp");
  wchar_t wide[MAX_PATH * 2];
  MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, MAX_PATH * 2);
  HANDLE file = CreateFileW(wide, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if(file == INVALID_HANDLE_VALUE) return;
  MINIDUMP_EXCEPTION_INFORMATION info{};
  info.ThreadId = s_crashThreadId;
  info.ExceptionPointers = s_exception;
  info.ClientPointers = FALSE;
  auto type = MINIDUMP_TYPE(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory | MiniDumpWithThreadInfo);
  MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, &info, nullptr, nullptr);
  CloseHandle(file);
}

// Runs on a thread of its own, so a crash from a stack overflow still has stack to work with
DWORD WINAPI writeCrashReport(void*) {
  char path[MAX_PATH * 2];
  reportName(path, sizeof path, "txt");
  wchar_t wide[MAX_PATH * 2];
  MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, MAX_PATH * 2);
  Report r;
  r.file = CreateFileW(wide, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if(r.file == INVALID_HANDLE_VALUE) return 1;
  char memory[256];
  memoryLine(memory, sizeof memory);
  r.line("David " DAVID_VERSION " (" DAVID_BUILD ") crash report");
  describeException(r, *s_exception->ExceptionRecord);
  if(s_reason[0]) r.line("reason: %s", s_reason);
  r.line("thread: %s", s_crashThreadId == s_mainThreadId ? "main" : "other");
  r.line("memory: %s", memory);
  r.line("state:  %s", currentState());
  r.line("log:    %s", log::file().c_str());
  r.line("");
  r.line("stack:");
  HANDLE thread = OpenThread(THREAD_ALL_ACCESS, FALSE, s_crashThreadId);
  writeStack(r, thread, *s_exception->ContextRecord, nullptr);
  if(thread) CloseHandle(thread);
  writeRecentLines(r);
  CloseHandle(r.file);
  writeMinidump();
  // The same news in the session log, which the next start points the user to
  Report toLog;
  toLog.toLog = true;
  toLog.line("CRASH: %s (0x%08lX), report in %s", exceptionName(s_exception->ExceptionRecord->ExceptionCode),
             s_exception->ExceptionRecord->ExceptionCode, path);
  return 0;
}

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS* e) {
  if(s_reported.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
  s_exception = e;
  s_crashThreadId = GetCurrentThreadId();
  HANDLE helper = CreateThread(nullptr, 0, writeCrashReport, nullptr, 0, nullptr);
  if(helper) {
    const DWORD WAIT_MS = 30000;
    WaitForSingleObject(helper, WAIT_MS);
    CloseHandle(helper);
  } else {
    writeCrashReport(nullptr);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

// Fatal CRT paths (terminate, abort, pure call, bad parameter) become one exception, so they share the report
const DWORD FATAL_CODE = 0xE0DA0001;

void fatal(const char* reason) {
  std::snprintf(s_reason, REASON_SIZE, "%s", reason);
  RaiseException(FATAL_CODE, EXCEPTION_NONCONTINUABLE, 0, nullptr);
}

void onAbortSignal(int) { fatal("abort()"); }
void onPureCall() { fatal("pure virtual function call"); }
void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
  fatal("invalid parameter passed to a CRT function");
}
#pragma endregion

#pragma region [ Windows: hang ]
// Pauses the main thread just long enough to copy its registers and stack, then walks the copy
void logMainThreadStack() {
  if(!s_mainThread || s_stackCopy.empty()) return;
  if(SuspendThread(s_mainThread) == DWORD(-1)) return;
  CONTEXT context{};
  context.ContextFlags = CONTEXT_FULL;
  bool gotContext = GetThreadContext(s_mainThread, &context);
#if defined(_M_X64)
  DWORD64 top = gotContext ? context.Rsp : 0;
#else
  DWORD64 top = 0;
#endif
  bool inStack = top && top < s_mainStackBase;
  size_t size = inStack ? size_t(std::min<DWORD64>(s_mainStackBase - top, s_stackCopy.size())) : 0;
  if(size) std::memcpy(s_stackCopy.data(), reinterpret_cast<const void*>(top), size);
  ResumeThread(s_mainThread);
  if(!size) return;
  s_copyFrom = top;
  s_copyTo = top + size;
  Report r;
  r.toLog = true;
  r.logPrefix = "  ";
  log::warn("main thread stack:");
  writeStack(r, s_mainThread, context, readCopiedStack);
}

void installPlatform() {
  s_mainThreadId = GetCurrentThreadId();
  DWORD access = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION;
  s_mainThread = OpenThread(access, FALSE, s_mainThreadId);
  auto* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
  s_mainStackBase = DWORD64(tib->StackBase);
  const size_t STACK_COPY = 1024 * 1024;  // the default main thread stack size
  s_stackCopy.resize(STACK_COPY);
  // Symbols load while the heap is healthy; the .pdb is looked for next to the exe
  char exe[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
  if(char* slash = std::strrchr(exe, '\\')) *slash = 0;
  SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
  SymInitialize(GetCurrentProcess(), exe, TRUE);
  SetUnhandledExceptionFilter(onUnhandledException);
  std::signal(SIGABRT, onAbortSignal);
  _set_purecall_handler(onPureCall);
  _set_invalid_parameter_handler(onInvalidParameter);
}
#pragma endregion

#else

#pragma region [ Linux ]
std::vector<char> s_altStack;
const int SIGNALS[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };

const char* signalName(int sig) {
  switch(sig) {
    case SIGSEGV: return "segmentation fault (SIGSEGV)";
    case SIGBUS: return "bus error (SIGBUS)";
    case SIGFPE: return "arithmetic error (SIGFPE)";
    case SIGILL: return "illegal instruction (SIGILL)";
    case SIGABRT: return "abort (SIGABRT)";
    default: return "signal";
  }
}

void onSignal(int sig) {
  if(!s_reported.exchange(true)) {
    char path[4096];
    reportName(path, sizeof path, "txt");
    Report r;
    r.file = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(r.file >= 0) {
      char memory[256];
      memoryLine(memory, sizeof memory);
      r.line("David " DAVID_VERSION " (" DAVID_BUILD ") crash report");
      r.line("what:   %s", signalName(sig));
      if(s_reason[0]) r.line("reason: %s", s_reason);
      r.line("memory: %s", memory);
      r.line("state:  %s", currentState());
      r.line("log:    %s", log::file().c_str());
      r.line("");
      r.line("stack:");
      void* frames[MAX_FRAMES];
      int count = backtrace(frames, MAX_FRAMES);
      backtrace_symbols_fd(frames, count, r.file);
      writeRecentLines(r);
      close(r.file);
    }
  }
  std::signal(sig, SIG_DFL);
  std::raise(sig);
}

void logMainThreadStack() {}

void installPlatform() {
  const size_t ALT_STACK = 64 * 1024;
  s_altStack.resize(ALT_STACK);
  stack_t ss{};
  ss.ss_sp = s_altStack.data();
  ss.ss_size = s_altStack.size();
  sigaltstack(&ss, nullptr);
  struct sigaction action{};
  action.sa_handler = onSignal;
  action.sa_flags = SA_ONSTACK;
  sigemptyset(&action.sa_mask);
  for(int sig : SIGNALS) sigaction(sig, &action, nullptr);
}
#pragma endregion

#endif

#pragma region [ Uncaught C++ exceptions ]
void onTerminate() {
  std::string what = "std::terminate (no exception)";
  if(std::exception_ptr current = std::current_exception()) {
    try {
      std::rethrow_exception(current);
    } catch(const std::bad_alloc&) {
      what = "out of memory (std::bad_alloc)";
    } catch(const std::exception& e) {
      what = std::string("uncaught C++ exception: ") + e.what();
    } catch(...) {
      what = "uncaught C++ exception of an unknown type";
    }
  }
#ifdef _WIN32
  fatal(what.c_str());
#else
  std::snprintf(s_reason, REASON_SIZE, "%s", what.c_str());
#endif
  std::abort();
}
#pragma endregion

#pragma region [ Watchdog ]
void watch() {
  const auto TICK = std::chrono::milliseconds(250);
  const uint64_t MEMORY_EVERY_MS = 5000;
  uint64_t nextMemoryCheck = 0;
  uint64_t loggedMb = processMb();
  while(!s_stop) {
    std::this_thread::sleep_for(TICK);
    uint64_t now = nowMs();
    uint64_t since = s_busySince.load();
    bool hung = since && now - since >= HANG_MS;
    if(hung && !s_hangLogged.exchange(true)) {
      log::warn(std::string("not responding: ") + s_busyWhat.load() + " has run for " +
                std::to_string((now - since) / 1000) + " s; state: " + currentState());
      logMainThreadStack();
    }
    if(now < nextMemoryCheck) continue;
    nextMemoryCheck = now + MEMORY_EVERY_MS;
    uint64_t mb = processMb();
    if(mb >= loggedMb + MEMORY_STEP_MB) {
      loggedMb = mb - mb % MEMORY_STEP_MB;
      log::info("memory: " + memoryInfo() + "; state: " + currentState());
    }
  }
}
#pragma endregion
}

void install(const std::string& folder) {
  s_folder = folder;
  installPlatform();
  std::set_terminate(onTerminate);
  s_stop = false;
  s_watchdog = std::thread(watch);
}

void uninstall() {
  s_stop = true;
  if(s_watchdog.joinable()) s_watchdog.join();
}

void setState(const std::string& text) {
  int next = 1 - s_stateIndex.load();
  std::snprintf(s_state[next], STATE_SIZE, "%s", text.c_str());
  s_stateIndex = next;
}

void busy(const char* what) {
  s_busyWhat = what;
  s_busySince = nowMs();
}

void idle() {
  uint64_t since = s_busySince.exchange(0);
  if(!since) return;
  uint64_t took = nowMs() - since;
  bool wasHung = s_hangLogged.exchange(false);
  std::string what = s_busyWhat.load();
  if(wasHung) log::warn(what + " responded again after " + std::to_string(took / 1000) + " s");
  else if(took >= SLOW_MS) log::warn(what + " took " + std::to_string(took) + " ms");
}

std::string systemInfo() {
  char buf[256];
  unsigned threads = std::thread::hardware_concurrency();
#ifdef _WIN32
  OSVERSIONINFOW version{};
  version.dwOSVersionInfoSize = sizeof version;
  using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  auto getVersion = ntdll ? reinterpret_cast<RtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
  if(getVersion) getVersion(&version);
  MEMORYSTATUSEX sys{};
  sys.dwLength = sizeof sys;
  GlobalMemoryStatusEx(&sys);
  std::snprintf(buf, sizeof buf, "Windows %lu.%lu.%lu, %u CPU threads, %llu MB RAM", version.dwMajorVersion,
                version.dwMinorVersion, version.dwBuildNumber, threads,
                (unsigned long long)(sys.ullTotalPhys / (1024 * 1024)));
#else
  struct utsname name{};
  uname(&name);
  struct sysinfo si{};
  sysinfo(&si);
  unsigned long long totalMb = (unsigned long long)si.totalram * si.mem_unit / (1024 * 1024);
  std::snprintf(buf, sizeof buf, "%s %s %s, %u CPU threads, %llu MB RAM", name.sysname, name.release, name.machine,
                threads, totalMb);
#endif
  return std::string("David " DAVID_VERSION " (" DAVID_BUILD "), ") + buf;
}

uint64_t freeMemoryMb() {
#ifdef _WIN32
  MEMORYSTATUSEX sys{};
  sys.dwLength = sizeof sys;
  GlobalMemoryStatusEx(&sys);
  return sys.ullAvailPhys / (1024 * 1024);
#else
  struct sysinfo si{};
  sysinfo(&si);
  return uint64_t(si.freeram) * si.mem_unit / (1024 * 1024);
#endif
}

std::string memoryInfo() {
  char buf[256];
  memoryLine(buf, sizeof buf);
  return buf;
}

}
