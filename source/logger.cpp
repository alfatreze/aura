#include "aura3ds/logger.hpp"

#include <cstdio>
#include <deque>
#include <sys/stat.h>

namespace aura3ds {
namespace {

constexpr size_t kMaxRingEntries = 24;
constexpr off_t kMaxLogBytes = 64 * 1024;

std::string gLogPath = "sdmc:/_aura/logs/aura.log";
std::deque<std::string> gRing;

const char* LevelTag(LogLevel lvl) {
    switch (lvl) {
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERR";
        case LogLevel::Info:
        default:              return "INFO";
    }
}

void RotateIfOversized(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) == 0 && st.st_size >= kMaxLogBytes) {
        std::string bak = path + ".1";
        std::remove(bak.c_str());
        std::rename(path.c_str(), bak.c_str());
    }
}

}  // namespace

void AuraLogSetPathForTests(const std::string& path) {
    gLogPath = path;
    gRing.clear();
}

void AuraLog(LogLevel level, const std::string& msg) {
    std::string line = std::string("[") + LevelTag(level) + "] " + msg;
    if (gRing.size() >= kMaxRingEntries) {
        gRing.pop_front();
    }
    gRing.push_back(line);

#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
    mkdir("sdmc:/_aura/logs", 0777);
#endif
    RotateIfOversized(gLogPath);
    FILE* f = std::fopen(gLogPath.c_str(), "ab");
    if (f) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fflush(f);
        std::fclose(f);
    }
}

std::vector<std::string> AuraLogRecentLines() {
    return std::vector<std::string>(gRing.begin(), gRing.end());
}

}  // namespace aura3ds
