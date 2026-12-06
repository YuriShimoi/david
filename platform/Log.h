#pragma once
#include <string>

// The session log: one file per run in the logs folder, every line flushed at once, so the file holds
// everything up to a crash or a forced close. The newest files are kept, older ones deleted.
namespace david::log {

// Opens david-YYYYMMDD-HHMMSS.log in folder (created if missing) and marks the session as running
void start(const std::string& folder);
// A clean exit: the last line, then the running mark goes away
void stop();

void info(const std::string& text);
void warn(const std::string& text);
void error(const std::string& text);

// The logs folder (with a trailing slash) and this session's file
std::string folder();
std::string file();
// The log of an earlier session that never reached stop() (a crash or a forced close), or empty
std::string unfinishedSession();
// Whether the session that writes logName (david-....log) still runs (another copy of David)
bool running(const std::string& logName);

// The last lines, kept in fixed buffers so a crash report can read them without allocating
int recentCount();
const char* recentLine(int index);  // 0 = the oldest kept line

}
