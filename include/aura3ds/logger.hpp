#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aura3ds {

enum class LogLevel : uint8_t {
    Info = 0,
    Warn = 1,
    Error = 2,
};

void AuraLog(LogLevel level, const std::string& msg);
std::vector<std::string> AuraLogRecentLines();
void AuraLogSetPathForTests(const std::string& path);

}  // namespace aura3ds
