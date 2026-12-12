#pragma once

// Minimal leveled logging to stderr (journald captures it under systemd).

#include <string>

namespace hwtel::log {

enum class Level { Debug = 0, Info = 1, Warning = 2, Error = 3 };

void setLevel(Level level);
Level level();
bool parseLevel(const std::string& text, Level& out);

void write(Level level, const std::string& message);
inline void debug(const std::string& message) { write(Level::Debug, message); }
inline void info(const std::string& message) { write(Level::Info, message); }
inline void warning(const std::string& message) { write(Level::Warning, message); }
inline void error(const std::string& message) { write(Level::Error, message); }

}  // namespace hwtel::log
