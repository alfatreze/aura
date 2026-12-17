#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
std::string PairingText(const std::array<uint8_t,16>& key);
#ifdef __3DS__
class SecureAir {
    std::array<uint8_t,16> key{};
    std::atomic<bool> stop{false};
    uint64_t deadline = 0;
    int listener = -1;
    Thread thread = nullptr;
    uint8_t model = 0;
    static void Run(void* instance);
public:
    bool Start(bool isNew, std::string& ip, std::string& shown);
    bool Expired() const { return thread && (stop.load() || osGetTime() >= deadline); }
    void Interrupt(){stop.store(true);}
    void Stop();
    ~SecureAir() {Stop();}
};
#endif
}
