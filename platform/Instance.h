#pragma once
#include <functional>
#include <string>
#include <vector>

namespace david::platform {

// One David per user: a later start that only opens files hands them to the running one, which opens them as
// tabs. Windows only for now; elsewhere every start keeps its own window.

// channel keeps Davids with their own config folder (dev checks) apart from the everyday one; empty for that

// Sends the files to a running David; true when it took them (this start can end)
bool sendToRunning(const std::string& channel, const std::vector<std::string>& files);

// Starts taking files from later starts. onFile runs on a worker thread, once per file. False when another
// David already listens.
bool listenForFiles(const std::string& channel, std::function<void(const std::string&)> onFile);
void stopListening();

}
