#pragma once
#include <cstdint>
#include <string>
namespace aura3ds::update {
constexpr uint64_t title = 0x000400000a0a0000ULL;
constexpr const char* dir = "sdmc:/_aura/update";
constexpr const char* receipt = "sdmc:/_aura/update/status.txt";
constexpr const char* sources[] = {"sdmc:/_aura/update/card.aup", "sdmc:/_aura/update/air.aup", "sdmc:/_aura/update/web.aup"};
constexpr const char* installer = "sdmc:/_aura/update/install.cia";
constexpr size_t limit = 15*1024*1024+512;
struct Package {
    uint16_t build = 0;
    uint32_t size = 0;
    std::string version, notes, digest, path;
};
bool inspect(const char* path, Package& out);
bool verifyPayload(const Package& package);
bool extract(const Package& package, const char* output);
bool record(const char* state, unsigned current, unsigned target);
bool installed(uint16_t& build);
bool runningNative();
bool prepareHandoff(const Package& package, std::string& error);
bool download(std::string& error);
bool newest(uint16_t current, Package& out, bool& invalid);
void reportBoot(unsigned build);
}
