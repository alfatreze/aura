#pragma once

#include "aura3ds/cia_installer.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura3ds/qr_scanner.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace aura3ds {

struct PendingIncomingPush {
    PushKind kind = PushKind::Cia;
    std::string filename;
    std::string destPath;
    uint64_t titleId = 0;
    uint64_t payloadSize = 0;
    std::array<uint8_t, 32> expectedSha256{};
};

struct ReceivedPush {
    PushKind kind = PushKind::Cia;
    std::string filename;
    std::string savedPath;
    uint64_t titleId = 0;
    uint64_t bytesWritten = 0;
    std::string sha256Hex;
};

/// @brief Opt-in Push v2 TCP + UDP discovery receiver (off by default, HMAC-SHA256 authenticated).
class AuraLensPushServer {
public:
    AuraLensPushServer() = default;
    ~AuraLensPushServer();

    bool Start(uint16_t port, std::string pairingCode, std::string modelLabel, uint32_t recvBufBytes);
    void Stop();
    bool IsListening() const { return _listenFd >= 0; }
    std::string LocalIpAddress() const { return _localIp; }
    std::string PairingCode() const { return _pairingCode; }

    bool HasPendingApproval() const { return _stage == RxStage::AwaitingApproval; }
    const PendingIncomingPush& PendingPush() const { return _pending; }

    /// @brief Explicit user confirmation from the 3DS Tap-to-Accept sheet.
    bool ApprovePendingPush();
    void DeclinePendingPush();

    /// @brief Polls UDP discovery + active TCP v2 stream once per frame.
    bool PollIncomingPush(ReceivedPush& outPush, InstallProgress& outProgress);

private:
    enum class RxStage : uint8_t { Idle = 0, ReadingHeader, ReadingName, AwaitingApproval, ReadingPayload };

    int _listenFd = -1;
    int _udpFd = -1;
    int _clientFd = -1;
    uint16_t _tcpPort = kPushTcpPort;
    uint32_t _recvBufBytes = 128 * 1024;
    RxStage _stage = RxStage::Idle;
    uint8_t _hdrBuf[kPushV2HeaderSize]{};
    size_t _hdrRead = 0;
    PushV2Header _header{};
    char _nameBuf[129]{};
    size_t _nameRead = 0;
    PendingIncomingPush _pending{};
    Sha256 _sha256{};
    void* _outFile = nullptr;
    uint64_t _bytesWritten = 0;
    std::string _activeDestPath;
    std::string _partPath;
    std::string _pairingCode = "000000";
    std::string _modelLabel = "Nintendo 3DS";
    std::string _localIp = "192.168.1.42";
    PushNonceGuard _nonceGuard{};

    void PollUdpDiscovery();
    void CloseClient(const char* replyLine = nullptr);
};

/// @brief Downloads a hash-pinned HTTPS .cia via libcurl + mbedtls using romfs:/cacert.pem into .part + atomic commit.
bool DownloadUrlToCia(
    const QrInstallRequest& req,
    const std::string& destPath,
    const InstallProgressCallback& cb,
    std::string& outError);

}  // namespace aura3ds
