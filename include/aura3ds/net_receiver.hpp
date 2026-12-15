#pragma once

#include "aura3ds/cia_installer.hpp"
#include "aura3ds/push_protocol.hpp"

#include <cstdint>
#include <string>

namespace aura3ds {

struct ReceivedPush {
    PushKind kind = PushKind::Cia;
    bool autoInstallDelete = false;
    std::string filename;
    std::string savedPath;
    uint64_t bytesWritten = 0;
};

/// @brief Non-blocking TCP listener receiving framed Aura Push v1 streams from `aura-lens push`.
class AuraLensPushServer {
public:
    AuraLensPushServer() = default;
    ~AuraLensPushServer();

    bool Start(uint16_t port = 5000);
    void Stop();
    bool IsListening() const { return _listenFd >= 0; }
    std::string LocalIpAddress() const { return _localIp; }

    /// @brief Polls incoming socket once per frame; returns true when a full framed payload passes CRC-32.
    bool PollIncomingPush(ReceivedPush& outPush, InstallProgress& outProgress);

private:
    enum class RxStage : uint8_t { Idle = 0, ReadingHeader, ReadingName, ReadingPayload };

    int _listenFd = -1;
    int _clientFd = -1;
    RxStage _stage = RxStage::Idle;
    uint8_t _hdrBuf[kPushHeaderSize]{};
    size_t _hdrRead = 0;
    PushHeader _header{};
    char _nameBuf[129]{};
    size_t _nameRead = 0;
    void* _outFile = nullptr;
    uint64_t _bytesWritten = 0;
    uint32_t _runningCrc = 0;
    std::string _activeDestPath;
    std::string _localIp = "192.168.1.42";

    void CloseClient(const char* replyLine = nullptr);
};

/// @brief Downloads a remote .cia from HTTP/HTTPS URL (e.g. from QR scan) via libcurl + mbedtls.
bool DownloadUrlToCia(const std::string& url, const std::string& destPath, const InstallProgressCallback& cb, std::string& outError);

}  // namespace aura3ds
