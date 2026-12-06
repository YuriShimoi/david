#pragma once
#include <cstdint>
#include <string>

// Crash reports and the hang watchdog. When the program dies (access violation, abort, an uncaught C++
// exception such as running out of memory, a CRT check) it writes crash-<time>.txt into the logs folder:
// the stack, memory use, what the app was doing and the last log lines; on Windows also a minidump.
// The watchdog logs the main thread's stack when the UI is stuck, since a forced close can't be caught.
namespace david::crash {

// Call once, on the main thread, after log::start
void install(const std::string& folder);
// Stops the watchdog before a clean exit
void uninstall();

// What the app is doing, for the reports (copied into a fixed buffer)
void setState(const std::string& text);

// The main loop marks the work it does, so the watchdog can tell a hang from waiting for input.
// Work that takes long is logged when it ends.
void busy(const char* what);
void idle();

// One-line summaries for the session log
std::string systemInfo();
std::string memoryInfo();
// Physical memory still free on the system
uint64_t freeMemoryMb();

}
