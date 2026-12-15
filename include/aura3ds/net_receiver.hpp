#pragma once

#include "aura3ds/cia_installer.hpp"

#include <cstdint>
#include <string>

namespace aura3ds {

/// @brief Non-blocking TCP listener receiving .cia pushes from `aura-lens push` on port 5000.
class AuraLensPushServer {
public:
    AuraLensPushServer() = default;
    ~AuraLensPushServer();

    bool Start(uint16_t port = 5000);
    void Stop();
    bool IsListening() const { return _listenFd >= 0; }
    std::string LocalIpAddress() const { return _localIp; }

    /// @brief Polls incoming socket once per frame; returns path of completed incoming .cia when done.
    bool PollIncomingCia(std::string& outSavedPath, InstallProgress& outProgress);

private:
    int _listenFd = -1;
    int _clientFd = -1;
    void* _outFile = nullptr;
    uint64_t _bytesWritten = 0;
    uint64_t _expectedSize = 0;
    std::string _activeDestPath;
    std::string _localIp = "192.168.1.42";
};

/// @brief Downloads a remote .cia from HTTP/HTTPS URL (e.g. from QR scan) via libcurl + mbedtls.
bool DownloadUrlToCia(const std::string& url, const std::string& destPath, const InstallProgressCallback& cb, std::string& outError);

}  // namespace aura3ds
