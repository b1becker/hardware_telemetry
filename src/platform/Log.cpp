#include "platform/Log.h"

#include <atomic>
#include <iostream>
#include <mutex>

namespace hwtel::log {

namespace {
std::atomic<int> currentLevel{static_cast<int>(Level::Info)};
std::mutex outputMutex;
}  // namespace

void setLevel(Level value)
{
    currentLevel = static_cast<int>(value);
}

Level level()
{
    return static_cast<Level>(currentLevel.load());
}

bool parseLevel(const std::string& text, Level& out)
{
    if (text == "debug") out = Level::Debug;
    else if (text == "info") out = Level::Info;
    else if (text == "warning") out = Level::Warning;
    else if (text == "error") out = Level::Error;
    else return false;
    return true;
}

void write(Level value, const std::string& message)
{
    if (static_cast<int>(value) < currentLevel.load())
        return;
    static const char* const names[] = {"debug", "info", "warning", "error"};
    std::lock_guard<std::mutex> lock(outputMutex);
    std::cerr << "[" << names[static_cast<int>(value)] << "] " << message << std::endl;
}

}  // namespace hwtel::log
