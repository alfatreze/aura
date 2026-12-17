#pragma once
#include "aura3ds/net_receiver.hpp"
#include <array>
#include <optional>
#include <mutex>
#include <deque>
#include <atomic>
#include <cstdint>
#include <string>
#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {

// One bounded presentation slot. Only the network thread owns the files.
// A decision must match the exact prompt shown, even across a timeout.
class AirInbox {
#ifdef __3DS__
    LightLock lock_{};
public:
    AirInbox(){ LightLock_Init(&lock_); }
    void lock(){ LightLock_Lock(&lock_); }
    void unlock(){ LightLock_Unlock(&lock_); }
#else
    std::mutex lock_;
public:
    void lock(){lock_.lock();}
    void unlock(){lock_.unlock();}
#endif
    std::optional<PendingIncomingPush> pending;
    unsigned ticket = 0;
    int answer = 0;
    bool eraseCia = false;
    std::string message;
    std::atomic<bool> inFlight{false};
    // The main thread collects these after joining the worker.
    struct Installer { ReceivedPush file; bool erase; };
    std::deque<Installer> installers;
    bool updateReady = false;
    bool reloadLibrary = false, reloadEffects = false;
    std::string fxId, fxDir;
    std::vector<StagedEffectSprite> sprites;
    void ClearStaging();
    ~AirInbox(){ClearStaging();}
    bool Decide(unsigned token, bool accept, bool remove) {
        std::lock_guard<AirInbox> guard(*this);
        if (!pending || token != ticket || answer) return false;
        answer = accept ? 1 : -1;
        eraseCia = remove;
        return true;
    }
    void Notify(std::string msg) {
        std::lock_guard<AirInbox> guard(*this);
        message = std::move(msg);
    }
};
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
    AirInbox inbox;
    bool Start(bool isNew, std::string& ip, std::string& shown);
    bool Expired() const { return thread && (stop.load() || (!inbox.inFlight.load() && osGetTime() >= deadline)); }
    void Interrupt(){stop.store(true);}
    void Stop();
    ~SecureAir() {Stop();}
};
#endif
}
