#include "app/App.h"
#include "platform/Log.h"
#include <SDL3/SDL_main.h>

#if defined(_WIN32) && defined(_DEBUG)
#include <windows.h>
#include <dbghelp.h>
#include <crtdbg.h>
#include <cstdio>
#pragma comment(lib, "dbghelp.lib")

// Debug builds: a failed CRT assert writes its message and a symbolized stack to %TEMP%\david-assert.txt
// and to the session log. Crashes in every build go to the crash reports (platform/Crash).
static FILE* openReport() {
  char path[MAX_PATH];
  GetTempPathA(MAX_PATH, path);
  strcat_s(path, "david-assert.txt");
  FILE* f = nullptr;
  return fopen_s(&f, path, "w") ? nullptr : f;
}

static void writeStack(FILE* f) {
  HANDLE proc = GetCurrentProcess();
  SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
  SymInitialize(proc, nullptr, TRUE);
  void* frames[48];
  USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
  alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
  auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
  for(USHORT i = 0; i < n; i++) {
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    DWORD64 addr = DWORD64(frames[i]), disp = 0;
    DWORD lineDisp = 0;
    IMAGEHLP_LINE64 line{ sizeof(IMAGEHLP_LINE64) };
    bool hasSym = SymFromAddr(proc, addr, &disp, sym);
    bool hasLine = SymGetLineFromAddr64(proc, addr, &lineDisp, &line);
    std::fprintf(f, "%2d %s  %s:%lu\n", i, hasSym ? sym->Name : "?", hasLine ? line.FileName : "", hasLine ? line.LineNumber : 0);
  }
}

static int assertHook(int, char* message, int*) {
  david::log::error(std::string("CRT assert: ") + (message ? message : ""));
  if(FILE* f = openReport()) {
    std::fprintf(f, "%s\n", message ? message : "");
    writeStack(f);
    std::fclose(f);
  }
  return FALSE;
}
#endif

int main(int argc, char** argv) {
#if defined(_WIN32) && defined(_DEBUG)
  _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, assertHook);
#endif
  david::App app;
  // A failed start keeps its log marked unfinished, so the next start points to it
  if(!app.init(argc, argv)) {
    if(app.handedOff()) return 0;
    david::log::error("start failed");
    return 1;
  }
  app.run();
  app.shutdown();
  return 0;
}
