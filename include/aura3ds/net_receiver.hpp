#pragma once

#include "aura3ds/backdrop_fx_loader.hpp"
#include "aura3ds/cia_installer.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura3ds/qr_scanner.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace aura3ds {

struct PendingIncomingPush {
    PushKind kind = PushKind::Cia;
    std::string filename;
    std::string destPath;
    std::string effectId;
    uint64_t titleId = 0;
    uint64_t payloadSize = 0;
    std::array<uint8_t, 32> expectedSha256{};
    bool replacesExisting = false;
};

struct ReceivedPush {
    PushKind kind = PushKind::Cia;
    std::string filename;
    std::string savedPath;
    uint64_t titleId = 0;
    uint64_t bytesWritten = 0;
    std::string sha256Hex;
};

#ifndef __3DS__
/// @brief Compatibility fixture for legacy Push v2 parsing and disk checks.
class AuraLensPushServer {
public:
    static constexpr uint64_t kSessionTtlMs = 300000ULL;
    static constexpr uint64_t kHeaderDeadlineMs = 15000ULL;
    static constexpr uint64_t kPayloadStallDeadlineMs = 30000ULL;
    static constexpr uint32_t kMaxAuthFailures = 5u;

    AuraLensPushServer() = default;
    ~AuraLensPushServer();

    bool Start(uint16_t port, std::string pairingCode, std::string modelLabel, uint32_t recvBufBytes);
    void Stop();
    bool IsListening() const { return _listenFd >= 0; }
    bool IsSessionExpired() const { return _sessionExpired; }
    bool IsLockedOut() const { return _lockedOut; }
    uint32_t AuthFailures() const { return _authFailures; }
    std::string LocalIpAddress() const { return _localIp; }
    std::string PairingCode() const { return _pairingCode; }

    bool HasPendingApproval() const { return _stage == RxStage::AwaitingApproval; }
    const PendingIncomingPush& PendingPush() const { return _pending; }

    /// @brief Explicit user confirmation from the 3DS Tap-to-Accept sheet.
    bool ApprovePendingPush();
    void DeclinePendingPush();

    /// @brief Polls UDP discovery + active TCP v2 stream once per frame.
    bool PollIncomingPush(ReceivedPush& outPush, InstallProgress& outProgress, bool pauseAcceptNew = false);

    // Host-testable session & verification primitives (also invoked by 3DS runtime loop).
    void BeginHostTestSession(std::string pairingCode, std::string effectsRoot, uint64_t nowMs);
    bool CheckSessionAndDeadlines(uint64_t nowMs, std::string* outCloseReply = nullptr);
    void RecordClientConnectedForTests(uint64_t nowMs, bool readingPayload);
    void RecordPayloadProgressForTests(uint64_t nowMs);
    bool ProcessReceivedHeaderAndName(
        const uint8_t rawHdr[kPushV2HeaderSize],
        std::string_view rawName,
        bool freeSpaceOk,
        uint64_t sdFreeBytes,
        std::string& outErrReply);
    bool ProcessReceivedHeaderAndName(
        const uint8_t rawHdr[kPushV2HeaderSize],
        std::string_view rawName,
        uint64_t sdFreeBytes,
        std::string& outErrReply);
    bool FinalizeClosedPartPayload(
        const std::string& partPath,
        const std::string& destPath,
        PushKind kind,
        const std::string& effectId,
        const std::array<uint8_t, 8>& nonce,
        const std::array<uint8_t, 32>& expectedSha,
        uint64_t expectedSize,
        std::string& outAckOrErrLine,
        std::string& outShaHex,
        std::string& outError,
        const std::function<void()>& onVerifyingHeartbeat = nullptr);

private:
    enum class RxStage : uint8_t { Idle = 0, ReadingHeader, ReadingName, AwaitingApproval, ReadingPayload };

    int _listenFd = -1;
    [[maybe_unused]] int _udpFd = -1;
    [[maybe_unused]] int _clientFd = -1;
    [[maybe_unused]] uint16_t _tcpPort = kPushTcpPort;
    [[maybe_unused]] uint32_t _recvBufBytes = 128 * 1024;
    RxStage _stage = RxStage::Idle;
    [[maybe_unused]] uint8_t _hdrBuf[kPushV2HeaderSize]{};
    size_t _hdrRead = 0;
    PushV2Header _header{};
    [[maybe_unused]] char _nameBuf[129]{};
    size_t _nameRead = 0;
    PendingIncomingPush _pending{};
    Sha256 _sha256{};
    [[maybe_unused]] void* _outFile = nullptr;
    uint64_t _bytesWritten = 0;
    std::string _activeDestPath;
    std::string _partPath;
    bool _ownsPartFile = false;
    std::string _pairingCode = "000000";
    std::string _modelLabel = "Nintendo 3DS";
    std::string _localIp = "192.168.1.42";
    std::string _effectsRoot = "sdmc:/_aura/effects";
    uint64_t _fxGenCounter = 0;
    std::string _activeFxStagingId;
    std::string _activeFxStagingDir;
    std::vector<StagedEffectSprite> _stagedFxSprites;
    PushNonceGuard _nonceGuard{};
    std::vector<uint8_t> _rxBuf;
    uint64_t _sessionStartMs = 0;
    uint64_t _clientConnectedMs = 0;
    uint64_t _lastProgressMs = 0;
    uint32_t _authFailures = 0;
    bool _sessionExpired = false;
    bool _lockedOut = false;

    void PollUdpDiscovery();
    void CloseClient(const char* replyLine = nullptr);
};

#endif

/// @brief Exclusively creates a unique `.part` temp file (`O_CREAT | O_EXCL | O_WRONLY`) so pre-existing `.part` files are never truncated (`R2-10`).
bool OpenExclusiveTempPartFile(
    const std::string& basePath,
    std::string& outPartPath,
    FILE*& outFile,
    bool& outOwnsFile,
    std::string& outError);

/// @brief Downloads a hash-pinned HTTPS .cia via libcurl + mbedtls using romfs:/cacert.pem into exclusive .part + atomic commit.
bool DownloadUrlToCia(
    const QrInstallRequest& req,
    const std::string& destPath,
    const InstallProgressCallback& cb,
    std::string& outError,
    std::string* outEffectiveOrigin = nullptr,
    const std::function<bool()>& shouldCancel = nullptr);

}  // namespace aura3ds
