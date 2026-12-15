#include "aura3ds/net_receiver.hpp"
#include "aura3ds/backdrop_fx_loader.hpp"
#include "aura/aura_atomic_fs.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __3DS__
#include <3ds.h>
#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace aura3ds {
namespace {

uint64_t MonotonicNowMs() {
#ifdef __3DS__
    const u64 ticks = svcGetSystemTick();
    return static_cast<uint64_t>(
        (ticks / SYSCLOCK_ARM11) * 1000ULL +
        ((ticks % SYSCLOCK_ARM11) * 1000ULL) / SYSCLOCK_ARM11);
#else
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
#endif
}

void EnsureDirSingle(const std::string& p) {
    if (p.empty()) return;
    mkdir(p.c_str(), 0777);
}

void EnsureDirTreePush(const std::string& path) {
    if (path.empty()) return;
    size_t pos = 0;
    const size_t colon = path.find(":/");
    if (colon != std::string::npos) {
        pos = colon + 2;
    } else if (path[0] == '/') {
        pos = 1;
    }
    while (pos < path.size()) {
        size_t next = path.find('/', pos);
        std::string sub = (next == std::string::npos) ? path : path.substr(0, next);
        if (!sub.empty()) EnsureDirSingle(sub);
        if (next == std::string::npos) break;
        pos = next + 1;
    }
}

#ifdef __3DS__
void EnsurePushParentDirs(PushKind kind, const std::string& destPath, const std::string& effectsRoot) {
    EnsureDirTreePush("sdmc:/cias");
    EnsureDirTreePush("sdmc:/roms/nds");
    EnsureDirTreePush("sdmc:/_aura/themes");
    EnsureDirTreePush(effectsRoot);
    EnsureDirTreePush("sdmc:/_aura/covers/nds");
    if (kind == PushKind::EffectJson || kind == PushKind::EffectSprite) {
        EnsureDirTreePush(effectsRoot + "/.staging");
    }
    size_t slash = destPath.find_last_of('/');
    if (slash != std::string::npos) {
        EnsureDirTreePush(destPath.substr(0, slash));
    }
}

bool QuerySdFreeBytes(uint64_t& outBytes) {
    outBytes = 0;
    FS_ArchiveResource res{};
    if (R_FAILED(FSUSER_GetArchiveResource(&res, SYSTEM_MEDIATYPE_SD))) {
        return false;
    }
    outBytes = static_cast<uint64_t>(res.clusterSize) * static_cast<uint64_t>(res.freeClusters);
    return true;
}

bool SendAllNonBlocking(int fd, const char* data, size_t len) {
    if (fd < 0 || !data) return false;
    size_t sent = 0;
    uint32_t stallCount = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            stallCount = 0;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (++stallCount > 40u) {
                return false;
            }
            svcSleepThread(2000000ULL);
            continue;
        }
        return false;
    }
    return true;
}
#endif

}  // namespace

AuraLensPushServer::~AuraLensPushServer() {
    Stop();
}

void AuraLensPushServer::CloseClient(const char* replyLine) {
#ifdef __3DS__
    if (_outFile) {
        std::fclose(static_cast<FILE*>(_outFile));
        _outFile = nullptr;
    }
    if (_ownsPartFile && !_partPath.empty()) {
        std::remove(_partPath.c_str());
    }
    if (_clientFd >= 0) {
        if (replyLine && replyLine[0] != '\0') {
            (void)SendAllNonBlocking(_clientFd, replyLine, std::strlen(replyLine));
        }
        close(_clientFd);
        _clientFd = -1;
    }
#else
    (void)replyLine;
#endif
    _stage = RxStage::Idle;
    _hdrRead = 0;
    _nameRead = 0;
    _bytesWritten = 0;
    _clientConnectedMs = 0;
    _lastProgressMs = 0;
    _pending = PendingIncomingPush{};
    _activeDestPath.clear();
    _partPath.clear();
    _ownsPartFile = false;
}

bool AuraLensPushServer::Start(uint16_t port, std::string pairingCode, std::string modelLabel, uint32_t recvBufBytes) {
    if (!IsValidPairingCode(pairingCode)) return false;
#ifdef __3DS__
    if (_listenFd >= 0) return true;

    _tcpPort = port;
    _pairingCode = std::move(pairingCode);
    _modelLabel = modelLabel.empty() ? "Nintendo 3DS" : std::move(modelLabel);
    _recvBufBytes = std::max<uint32_t>(recvBufBytes, 64 * 1024);
    _effectsRoot = "sdmc:/_aura/effects";
    _nonceGuard.Reset();
    _authFailures = 0;
    _sessionExpired = false;
    _lockedOut = false;
    _sessionStartMs = MonotonicNowMs();

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (fd < 0) return false;

    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    int rcvSz = static_cast<int>(_recvBufBytes);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvSz, sizeof(rcvSz));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(fd, 1) != 0) {
        close(fd);
        return false;
    }

    // Bind non-blocking UDP discovery responder on port 5001 (pairing code is NEVER broadcast).
    int ufd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (ufd >= 0) {
        int uflags = fcntl(ufd, F_GETFL, 0);
        fcntl(ufd, F_SETFL, uflags | O_NONBLOCK);
        setsockopt(ufd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        struct sockaddr_in uaddr{};
        uaddr.sin_family = AF_INET;
        uaddr.sin_port = htons(kPushUdpDiscoveryPort);
        uaddr.sin_addr.s_addr = INADDR_ANY;
        if (bind(ufd, reinterpret_cast<struct sockaddr*>(&uaddr), sizeof(uaddr)) != 0) {
            close(ufd);
            ufd = -1;
        }
    }

    _listenFd = fd;
    _udpFd = ufd;
    _rxBuf.resize(32768);

    u32 ip = static_cast<u32>(gethostid());
    struct in_addr ina{};
    ina.s_addr = ip;
    char ipBuf[32] = {};
    if (inet_ntop(AF_INET, &ina, ipBuf, sizeof(ipBuf))) {
        _localIp = ipBuf;
    }
    return true;
#else
    (void)port; (void)modelLabel; (void)recvBufBytes;
    _pairingCode = std::move(pairingCode);
    _sessionStartMs = MonotonicNowMs();
    _authFailures = 0;
    _sessionExpired = false;
    _lockedOut = false;
    return false;
#endif
}

void AuraLensPushServer::Stop() {
    CloseClient(nullptr);
#ifdef __3DS__
    if (_listenFd >= 0) {
        close(_listenFd);
        _listenFd = -1;
    }
    if (_udpFd >= 0) {
        close(_udpFd);
        _udpFd = -1;
    }
#endif
    _rxBuf.clear();
    _rxBuf.shrink_to_fit();
}

void AuraLensPushServer::PollUdpDiscovery() {
#ifdef __3DS__
    if (_udpFd < 0) return;
    u8 probeBuf[64]{};
    struct sockaddr_in sender{};
    socklen_t slen = sizeof(sender);
    ssize_t n = recvfrom(_udpFd, probeBuf, sizeof(probeBuf), 0, reinterpret_cast<struct sockaddr*>(&sender), &slen);
    if (n > 0 && ParseDiscoveryProbe(probeBuf, static_cast<size_t>(n))) {
        std::string reply = FormatDiscoveryReply(_localIp, _tcpPort, _modelLabel);
        sendto(_udpFd, reply.data(), reply.size(), 0, reinterpret_cast<const struct sockaddr*>(&sender), slen);
    }
#endif
}

void AuraLensPushServer::BeginHostTestSession(std::string pairingCode, std::string effectsRoot, uint64_t nowMs) {
    _pairingCode = std::move(pairingCode);
    _effectsRoot = effectsRoot.empty() ? "sdmc:/_aura/effects" : std::move(effectsRoot);
    _nonceGuard.Reset();
    _authFailures = 0;
    _sessionExpired = false;
    _lockedOut = false;
    _sessionStartMs = nowMs;
    _stage = RxStage::Idle;
    _clientConnectedMs = 0;
    _lastProgressMs = 0;
}

void AuraLensPushServer::RecordClientConnectedForTests(uint64_t nowMs, bool readingPayload) {
    _clientConnectedMs = nowMs;
    _lastProgressMs = nowMs;
    _stage = readingPayload ? RxStage::ReadingPayload : RxStage::ReadingHeader;
}

void AuraLensPushServer::RecordPayloadProgressForTests(uint64_t nowMs) {
    _lastProgressMs = nowMs;
}

bool AuraLensPushServer::CheckSessionAndDeadlines(uint64_t nowMs, std::string* outCloseReply) {
    if (outCloseReply) outCloseReply->clear();
    if (_lockedOut) {
        if (outCloseReply) *outCloseReply = "ERR:Session locked out\n";
        return false;
    }
    if (_sessionStartMs != 0 && nowMs >= _sessionStartMs &&
        (nowMs - _sessionStartMs) >= kSessionTtlMs &&
        _stage != RxStage::ReadingPayload) {
        _sessionExpired = true;
        if (outCloseReply) *outCloseReply = "ERR:Session expired\n";
        return false;
    }
    if ((_stage == RxStage::ReadingHeader || _stage == RxStage::ReadingName) &&
        _clientConnectedMs != 0 && nowMs >= _clientConnectedMs &&
        (nowMs - _clientConnectedMs) > kHeaderDeadlineMs) {
        if (outCloseReply) *outCloseReply = "ERR:Header timeout\n";
        return false;
    }
    if (_stage == RxStage::ReadingPayload &&
        _lastProgressMs != 0 && nowMs >= _lastProgressMs &&
        (nowMs - _lastProgressMs) > kPayloadStallDeadlineMs) {
        if (outCloseReply) *outCloseReply = "ERR:Payload stall timeout\n";
        return false;
    }
    return true;
}

bool AuraLensPushServer::ProcessReceivedHeaderAndName(
    const uint8_t rawHdr[kPushV2HeaderSize],
    std::string_view rawName,
    bool freeSpaceOk,
    uint64_t sdFreeBytes,
    std::string& outErrReply) {

    outErrReply.clear();
    if (_lockedOut) {
        outErrReply = "ERR:Push locked after 5 failed attempts\n";
        return false;
    }
    PushV2Header hdr{};
    if (!DecodePushV2Header(rawHdr, hdr)) {
        outErrReply = "ERR:Push v2 header invalid or unsupported version\n";
        return false;
    }
    std::string safeName;
    if (!SanitizePushFilename(rawName, safeName)) {
        outErrReply = "ERR:Invalid filename\n";
        return false;
    }
    if (!VerifyPushV2Hmac(rawHdr, safeName, _pairingCode)) {
        ++_authFailures;
        if (_authFailures >= kMaxAuthFailures) {
            _lockedOut = true;
            outErrReply = "ERR:Push locked after 5 failed attempts\n";
        } else {
            outErrReply = "ERR:Invalid pairing code HMAC\n";
        }
        return false;
    }
    if (!_nonceGuard.CheckAndRecord(hdr.nonce)) {
        outErrReply = "ERR:Replayed nonce\n";
        return false;
    }

    std::string destPath;
    std::string effectId;
    bool replacesExisting = false;

    if (hdr.kind == PushKind::EffectJson || hdr.kind == PushKind::EffectSprite) {
        std::string targetFile;
        if (!ParseEffectWireFilename(hdr.kind, safeName, effectId, targetFile)) {
            outErrReply = "ERR:Invalid effect wire filename\n";
            return false;
        }
        if (_activeFxStagingId != effectId || _activeFxStagingDir.empty()) {
            ++_fxGenCounter;
            _activeFxStagingId = effectId;
            _activeFxStagingDir = _effectsRoot + "/.staging/" + effectId + "/g" + std::to_string(_fxGenCounter);
            _stagedFxSprites.clear();
        }
        destPath = _activeFxStagingDir + "/" + targetFile;
        const std::string liveDir = _effectsRoot + "/" + effectId;
        struct stat liveSt{};
        if (stat(liveDir.c_str(), &liveSt) == 0 && S_ISDIR(liveSt.st_mode)) {
            replacesExisting = true;
        }
    } else {
        destPath = ResolvePushDestination(hdr.kind, safeName);
        if (destPath.empty()) {
            outErrReply = "ERR:Invalid destination path\n";
            return false;
        }
        const AuraProbeStatus probe = aura_fs_probe_file(destPath.c_str());
        if (probe == AURA_PROBE_ERROR) {
            outErrReply = "ERR:Failed probing destination path\n";
            return false;
        }
        if (probe == AURA_PROBE_REGULAR) {
            outErrReply = "ERR:File already exists\n";
            return false;
        }
    }

    static constexpr uint64_t kHeadroom = 16ULL * 1024ULL * 1024ULL;
    if (!freeSpaceOk ||
        hdr.payloadSize > std::numeric_limits<uint64_t>::max() - kHeadroom ||
        sdFreeBytes < hdr.payloadSize + kHeadroom) {
        outErrReply = freeSpaceOk ? "ERR:Insufficient SD free space\n" : "ERR:SD free space unavailable\n";
        return false;
    }

    _header = hdr;
    _pending = PendingIncomingPush{};
    _pending.kind = hdr.kind;
    _pending.filename = safeName;
    _pending.destPath = destPath;
    _pending.effectId = effectId;
    _pending.titleId = hdr.titleId;
    _pending.payloadSize = hdr.payloadSize;
    _pending.expectedSha256 = hdr.payloadSha256;
    _pending.replacesExisting = replacesExisting;
    _stage = RxStage::AwaitingApproval;
    return true;
}

bool AuraLensPushServer::ProcessReceivedHeaderAndName(
    const uint8_t rawHdr[kPushV2HeaderSize],
    std::string_view rawName,
    uint64_t sdFreeBytes,
    std::string& outErrReply) {

    return ProcessReceivedHeaderAndName(rawHdr, rawName, true, sdFreeBytes, outErrReply);
}

bool AuraLensPushServer::FinalizeClosedPartPayload(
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
    const std::function<void()>& onVerifyingHeartbeat) {

    outAckOrErrLine.clear();
    outShaHex.clear();
    outError.clear();

    std::array<uint8_t, 32> diskSha{};
    uint64_t diskBytes = 0;
    if (!ComputeFileSha256(partPath, diskSha, diskBytes, onVerifyingHeartbeat) ||
        diskBytes != expectedSize ||
        !ConstantTimeEquals(diskSha.data(), expectedSha.data(), 32)) {
        std::remove(partPath.c_str());
        outError = "Closed-file SHA-256 verification failed";
        outAckOrErrLine = "ERR:SHA256 mismatch\n";
        return false;
    }

    const bool allowReplace = (kind == PushKind::EffectJson || kind == PushKind::EffectSprite);
    if (!SafeCommitPartFile(partPath, destPath, outError, allowReplace)) {
        std::remove(partPath.c_str());
        outAckOrErrLine = "ERR:Failed finalizing file\n";
        return false;
    }

    const std::string shaHex = Sha256ToHex(diskSha);
    if (kind == PushKind::EffectSprite) {
        size_t slash = destPath.find_last_of('/');
        const std::string spriteName = (slash == std::string::npos) ? destPath : destPath.substr(slash + 1);
        const std::string parentDir = (slash == std::string::npos) ? std::string{} : destPath.substr(0, slash);
        if (_activeFxStagingId != effectId || _activeFxStagingDir != parentDir) {
            _activeFxStagingId = effectId;
            _activeFxStagingDir = parentDir;
            _stagedFxSprites.clear();
        }
        bool replaced = false;
        for (auto& s : _stagedFxSprites) {
            if (s.filename == spriteName) {
                s.sha256Hex = shaHex;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            _stagedFxSprites.push_back(StagedEffectSprite{spriteName, shaHex});
        }
    } else if (kind == PushKind::EffectJson) {
        size_t slash = destPath.find_last_of('/');
        const std::string stagingDir = (slash == std::string::npos) ? (_effectsRoot + "/.staging/" + effectId) : destPath.substr(0, slash);
        std::vector<StagedEffectSprite> manifestSprites;
        if (_activeFxStagingId == effectId && _activeFxStagingDir == stagingDir) {
            manifestSprites = _stagedFxSprites;
        }
        if (!CommitStagedEffectBundleGen(_effectsRoot, effectId, stagingDir, manifestSprites, outError)) {
            outAckOrErrLine = "ERR:Effect bundle validation failed\n";
            return false;
        }
        _activeFxStagingId.clear();
        _activeFxStagingDir.clear();
        _stagedFxSprites.clear();
    }

    outShaHex = shaHex;
    outAckOrErrLine = FormatAuthenticatedPushAck(nonce, diskSha, _pairingCode);
    return true;
}

bool AuraLensPushServer::ApprovePendingPush() {
#ifdef __3DS__
    if (_stage != RxStage::AwaitingApproval || _clientFd < 0) return false;
    EnsurePushParentDirs(_pending.kind, _pending.destPath, _effectsRoot);
    _activeDestPath = _pending.destPath;

    const bool allowReplace = (_pending.kind == PushKind::EffectJson || _pending.kind == PushKind::EffectSprite);
    if (!allowReplace) {
        const AuraProbeStatus probe = aura_fs_probe_file(_activeDestPath.c_str());
        if (probe != AURA_PROBE_ABSENT) {
            CloseClient(probe == AURA_PROBE_REGULAR ? "ERR:File already exists\n" : "ERR:Failed probing destination\n");
            return false;
        }
    }

    FILE* fp = nullptr;
    std::string partErr;
    if (!OpenExclusiveTempPartFile(_activeDestPath, _partPath, fp, _ownsPartFile, partErr)) {
        CloseClient("ERR:Failed creating unique .part file\n");
        return false;
    }
    _outFile = fp;

    const std::string acceptLine =
        FormatAuthenticatedPushAccept(_header.nonce, _header.payloadSha256, _pairingCode);
    if (acceptLine.empty() || !SendAllNonBlocking(_clientFd, acceptLine.data(), acceptLine.size())) {
        CloseClient(nullptr);
        return false;
    }

    _sha256.Init();
    _bytesWritten = 0;
    _lastProgressMs = MonotonicNowMs();
    _stage = RxStage::ReadingPayload;
    return true;
#else
    return false;
#endif
}

void AuraLensPushServer::DeclinePendingPush() {
    if (_stage == RxStage::AwaitingApproval) {
        CloseClient("ERR:Declined by user\n");
    }
}

bool AuraLensPushServer::PollIncomingPush(ReceivedPush& outPush, InstallProgress& outProgress, bool pauseAcceptNew) {
#ifdef __3DS__
    if (_listenFd < 0) return false;

    const uint64_t nowMs = MonotonicNowMs();
    std::string deadlineReply;
    if (!CheckSessionAndDeadlines(nowMs, &deadlineReply)) {
        if (_sessionExpired || _lockedOut) {
            CloseClient(deadlineReply.empty() ? nullptr : deadlineReply.c_str());
            Stop();
            return false;
        }
        CloseClient(deadlineReply.empty() ? nullptr : deadlineReply.c_str());
        return false;
    }

    PollUdpDiscovery();

    if (_clientFd < 0) {
        if (pauseAcceptNew) {
            return false;
        }
        int cfd = accept(_listenFd, nullptr, nullptr);
        if (cfd >= 0) {
            int flags = fcntl(cfd, F_GETFL, 0);
            fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
            int rcvSz = static_cast<int>(_recvBufBytes);
            setsockopt(cfd, SOL_SOCKET, SO_RCVBUF, &rcvSz, sizeof(rcvSz));

            _clientFd = cfd;
            _stage = RxStage::ReadingHeader;
            _hdrRead = 0;
            _nameRead = 0;
            _bytesWritten = 0;
            _clientConnectedMs = nowMs;
            _lastProgressMs = nowMs;
            outProgress = InstallProgress{};
            outProgress.active = true;
            outProgress.title = "Aura Lens Push v2";
            outProgress.statusLine = "Authenticating...";
        }
        return false;
    }

    if (_stage == RxStage::ReadingHeader) {
        ssize_t n = recv(_clientFd, _hdrBuf + _hdrRead, kPushV2HeaderSize - _hdrRead, 0);
        if (n > 0) {
            _hdrRead += static_cast<size_t>(n);
            if (_hdrRead == kPushV2HeaderSize) {
                if (!DecodePushV2Header(_hdrBuf, _header)) {
                    CloseClient("ERR:Push v2 header invalid or unsupported version\n");
                    return false;
                }
                _stage = RxStage::ReadingName;
                _nameRead = 0;
            }
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            CloseClient(nullptr);
        }
        return false;
    }

    if (_stage == RxStage::ReadingName) {
        ssize_t n = recv(_clientFd, _nameBuf + _nameRead, _header.nameLen - _nameRead, 0);
        if (n > 0) {
            _nameRead += static_cast<size_t>(n);
            if (_nameRead == _header.nameLen) {
                _nameBuf[_header.nameLen] = '\0';
                std::string errReply;
                uint64_t freeBytes = 0;
                const bool freeOk = QuerySdFreeBytes(freeBytes);
                if (!ProcessReceivedHeaderAndName(
                        _hdrBuf,
                        std::string_view(_nameBuf, _header.nameLen),
                        freeOk,
                        freeBytes,
                        errReply)) {
                    CloseClient(errReply.c_str());
                    if (_lockedOut) {
                        Stop();
                    }
                    return false;
                }

                outProgress.active = true;
                outProgress.title = _pending.filename;
                outProgress.bytesTotal = _header.payloadSize;
                outProgress.statusLine = _pending.replacesExisting
                    ? "Replaces existing FX — tap Accept"
                    : "Tap Accept on 3DS to receive...";
            }
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            CloseClient(nullptr);
        }
        return false;
    }

    if (_stage == RxStage::AwaitingApproval) {
        return false;
    }

    if (_stage == RxStage::ReadingPayload) {
        if (_rxBuf.size() < 32768) _rxBuf.resize(32768);
        size_t toRead = static_cast<size_t>(std::min<uint64_t>(_rxBuf.size(), _header.payloadSize - _bytesWritten));
        ssize_t n = recv(_clientFd, _rxBuf.data(), toRead, 0);
        if (n > 0) {
            _lastProgressMs = nowMs;
            size_t want = static_cast<size_t>(n);
            size_t wrote = std::fwrite(_rxBuf.data(), 1, want, static_cast<FILE*>(_outFile));
            if (wrote != want) {
                CloseClient("ERR:SD write error during transfer\n");
                outProgress.active = false;
                outProgress.failed = true;
                outProgress.statusLine = "SD write error";
                return false;
            }
            _sha256.Update(_rxBuf.data(), want);
            _bytesWritten += static_cast<uint64_t>(want);

            outProgress.active = true;
            outProgress.bytesDone = _bytesWritten;
            outProgress.bytesTotal = _header.payloadSize;
            outProgress.percent = static_cast<uint8_t>((_bytesWritten * 100ULL) / _header.payloadSize);
            outProgress.statusLine = "Receiving Push v2...";

            if (_bytesWritten == _header.payloadSize) {
                FILE* outFp = static_cast<FILE*>(_outFile);
                _outFile = nullptr;
                bool syncOk = aura_fs_sync_file(outFp);
                bool closeOk = (std::fclose(outFp) == 0);
                if (!syncOk || !closeOk) {
                    CloseClient("ERR:SD sync/close error\n");
                    outProgress.active = false;
                    outProgress.failed = true;
                    outProgress.statusLine = "SD sync/close error";
                    return false;
                }
                aura_fs_sync_parent_dir(_partPath.c_str());

                auto computed = _sha256.Final();
                if (!ConstantTimeEquals(computed.data(), _header.payloadSha256.data(), 32)) {
                    CloseClient("ERR:SHA256 mismatch\n");
                    outProgress.active = false;
                    outProgress.failed = true;
                    outProgress.statusLine = "Transfer SHA-256 mismatch";
                    return false;
                }

                std::string ackOrErr;
                std::string shaHex;
                std::string finErr;
                auto heartbeat = [this]() {
                    static constexpr const char kVerifying[] = "VERIFYING\n";
                    if (_clientFd >= 0) {
                        (void)SendAllNonBlocking(_clientFd, kVerifying, sizeof(kVerifying) - 1);
                    }
                };
                if (!FinalizeClosedPartPayload(
                        _partPath,
                        _activeDestPath,
                        _pending.kind,
                        _pending.effectId,
                        _header.nonce,
                        _header.payloadSha256,
                        _header.payloadSize,
                        ackOrErr,
                        shaHex,
                        finErr,
                        heartbeat)) {
                    CloseClient(ackOrErr.c_str());
                    outProgress.active = false;
                    outProgress.failed = true;
                    outProgress.statusLine = finErr.empty() ? "Finalize failed" : finErr;
                    return false;
                }

                _partPath.clear();
                _ownsPartFile = false;
                outPush.kind = _header.kind;
                outPush.filename = _pending.filename;
                outPush.savedPath = (_pending.kind == PushKind::EffectJson)
                    ? (_effectsRoot + "/" + _pending.effectId + "/effect.json")
                    : _activeDestPath;
                outPush.titleId = _header.titleId;
                outPush.bytesWritten = _bytesWritten;
                outPush.sha256Hex = shaHex;
                CloseClient(ackOrErr.c_str());
                return true;
            }
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            CloseClient("ERR:Truncated transfer\n");
        }
    }
    return false;
#else
    (void)outPush; (void)outProgress; (void)pauseAcceptNew;
    return false;
#endif
}

bool OpenExclusiveTempPartFile(
    const std::string& basePath,
    std::string& outPartPath,
    FILE*& outFile,
    bool& outOwnsFile,
    std::string& outError) {

    outPartPath.clear();
    outFile = nullptr;
    outOwnsFile = false;
    outError.clear();
    if (basePath.empty()) {
        outError = "Invalid temp target path";
        return false;
    }

    size_t slash = basePath.find_last_of('/');
    if (slash != std::string::npos) {
        EnsureDirTreePush(basePath.substr(0, slash));
    }

    for (uint32_t attempt = 0; attempt < 64; ++attempt) {
        std::string candidate = (attempt == 0)
            ? (basePath + ".part")
            : (basePath + ".part." + std::to_string(attempt));
        int fd = open(candidate.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0666);
        if (fd < 0) {
            if (errno == EEXIST) {
                continue;
            }
            outError = "Failed creating exclusive .part file";
            return false;
        }
        FILE* fp = fdopen(fd, "wb");
        if (!fp) {
            close(fd);
            std::remove(candidate.c_str());
            outError = "Failed wrapping exclusive .part descriptor";
            return false;
        }
        outPartPath = std::move(candidate);
        outFile = fp;
        outOwnsFile = true;
        return true;
    }

    outError = "Too many colliding .part files";
    return false;
}

bool DownloadUrlToCia(
    const QrInstallRequest& req,
    const std::string& destPath,
    const InstallProgressCallback& cb,
    std::string& outError,
    std::string* outEffectiveOrigin,
    const std::function<bool()>& shouldCancel) {

    if (outEffectiveOrigin) outEffectiveOrigin->clear();

    std::array<uint8_t, 32> expectedSha{};
    if (!ParseHexSha256(req.expectedSha256Hex, expectedSha)) {
        outError = "Missing or invalid SHA-256 pin";
        return false;
    }

    ParsedHttpsUrl parsedInitial;
    std::string urlErr;
    if (!ParseHttpsUrlStrict(req.url, parsedInitial, urlErr)) {
        outError = urlErr.empty() ? "Only strict HTTPS URLs are permitted" : urlErr;
        return false;
    }

#ifdef __3DS__
    mkdir("sdmc:/cias", 0777);

    const AuraProbeStatus existing = aura_fs_probe_file(destPath.c_str());
    if (existing == AURA_PROBE_ERROR) {
        outError = "Failed probing destination file path";
        return false;
    }
    if (existing == AURA_PROBE_REGULAR) {
        outError = "Target file already exists (refusing overwrite)";
        return false;
    }

    uint64_t sdFree = 0;
    if (!QuerySdFreeBytes(sdFree) || sdFree < 32ULL * 1024ULL * 1024ULL) {
        outError = "Insufficient or unavailable SD free space for download";
        return false;
    }

    std::string partPath;
    FILE* f = nullptr;
    bool ownsPartFile = false;
    if (!OpenExclusiveTempPartFile(destPath, partPath, f, ownsPartFile, outError)) {
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        std::fclose(f);
        if (ownsPartFile) std::remove(partPath.c_str());
        outError = "curl_easy_init failed";
        return false;
    }

    struct StreamCtx {
        FILE* file = nullptr;
        Sha256 sha{};
        uint64_t totalBytes = 0;
        bool writeError = false;
        bool limitExceeded = false;
        bool cancelled = false;
        std::string title;
        InstallProgressCallback progressCb;
        std::function<bool()> cancelFn;
    };
    StreamCtx ctx;
    ctx.file = f;
    ctx.sha.Init();
    ctx.title = req.filename;
    ctx.progressCb = cb;
    ctx.cancelFn = shouldCancel;

    auto writeCb = +[](void* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
        auto* c = static_cast<StreamCtx*>(userdata);
        size_t bytes = size * nmemb;
        if (bytes == 0) return 0;
        if (c->totalBytes + bytes > kPushMaxPayloadBytes) {
            c->limitExceeded = true;
            return 0;
        }
        size_t wrote = std::fwrite(ptr, 1, bytes, c->file);
        if (wrote != bytes) {
            c->writeError = true;
            return 0;
        }
        c->sha.Update(ptr, wrote);
        c->totalBytes += wrote;
        return wrote;
    };

    auto xferCb = +[](void* userdata, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) -> int {
        auto* c = static_cast<StreamCtx*>(userdata);
        if (c->cancelFn && c->cancelFn()) {
            c->cancelled = true;
            return 1;
        }
        if (c->progressCb) {
            InstallProgress p;
            p.active = true;
            p.bytesDone = static_cast<uint64_t>(dlnow > 0 ? dlnow : 0);
            p.bytesTotal = static_cast<uint64_t>(dltotal > 0 ? dltotal : 0);
            if (dltotal > 0 && dlnow >= 0) {
                p.percent = static_cast<uint8_t>(std::min<uint64_t>(99ULL, (static_cast<uint64_t>(dlnow) * 100ULL) / static_cast<uint64_t>(dltotal)));
            }
            p.title = c->title;
            p.statusLine = "Downloading .cia over TLS (B: Cancel)...";
            c->progressCb(p);
        }
        return 0;
    };

    bool setoptOk = true;
    auto checkOpt = [&](CURLcode c) {
        if (c != CURLE_OK) setoptOk = false;
    };

    checkOpt(curl_easy_setopt(curl, CURLOPT_URL, parsedInitial.normalizedUrl.c_str()));
    checkOpt(curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L));
#if defined(LIBCURL_VERSION_NUM) && LIBCURL_VERSION_NUM >= 0x075500
    checkOpt(curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https"));
    checkOpt(curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https"));
#else
    checkOpt(curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS));
    checkOpt(curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS));
#endif
    checkOpt(curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(kPushMaxPayloadBytes)));
    checkOpt(curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCb));
    checkOpt(curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx));
    checkOpt(curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferCb));
    checkOpt(curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx));
    checkOpt(curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L));
    checkOpt(curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem"));

    if (!setoptOk) {
        curl_easy_cleanup(curl);
        std::fclose(f);
        if (ownsPartFile) std::remove(partPath.c_str());
        outError = "Failed configuring strict HTTPS transfer options";
        return false;
    }

    if (cb) {
        InstallProgress p;
        p.active = true;
        p.percent = 5;
        p.title = req.filename;
        p.statusLine = "Verifying TLS & fetching .cia (B: Cancel)...";
        cb(p);
    }

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    CURLcode httpInfoRc = curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    char* effUrlRaw = nullptr;
    CURLcode effUrlRc = curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effUrlRaw);

    bool syncOk = aura_fs_sync_file(f);
    bool closeOk = (std::fclose(f) == 0);
    curl_easy_cleanup(curl);

    if (ctx.cancelled || ctx.limitExceeded || ctx.writeError || !syncOk || !closeOk ||
        res != CURLE_OK || httpInfoRc != CURLE_OK || (httpCode >= 400 && httpCode != 0) ||
        ctx.totalBytes == 0 || effUrlRc != CURLE_OK || !effUrlRaw || effUrlRaw[0] == '\0') {
        if (ownsPartFile) std::remove(partPath.c_str());
        if (ctx.cancelled) outError = "Download cancelled";
        else if (ctx.limitExceeded) outError = "Payload exceeds 4 GiB limit";
        else if (ctx.writeError || !syncOk || !closeOk) outError = "SD write/sync failure during download";
        else if (res != CURLE_OK) outError = curl_easy_strerror(res);
        else if (httpInfoRc != CURLE_OK) outError = "Missing HTTP status code";
        else if (effUrlRc != CURLE_OK || !effUrlRaw || effUrlRaw[0] == '\0') outError = "Missing effective HTTPS URL";
        else outError = "HTTP " + std::to_string(httpCode);
        return false;
    }

    ParsedHttpsUrl effParsed;
    std::string effErr;
    if (!ParseHttpsUrlStrict(std::string(effUrlRaw), effParsed, effErr)) {
        if (ownsPartFile) std::remove(partPath.c_str());
        outError = "Redirected URL failed HTTPS validation";
        return false;
    }
    if (outEffectiveOrigin) {
        *outEffectiveOrigin = effParsed.origin;
    }

    auto actualSha = ctx.sha.Final();
    if (!ConstantTimeEquals(actualSha.data(), expectedSha.data(), 32)) {
        if (ownsPartFile) std::remove(partPath.c_str());
        outError = "Downloaded file failed SHA-256 verification";
        return false;
    }

    std::array<uint8_t, 32> diskSha{};
    uint64_t diskBytes = 0;
    if (!ComputeFileSha256(partPath, diskSha, diskBytes) ||
        diskBytes != ctx.totalBytes ||
        !ConstantTimeEquals(diskSha.data(), expectedSha.data(), 32)) {
        if (ownsPartFile) std::remove(partPath.c_str());
        outError = "Downloaded .part failed closed-file SHA-256 verification";
        return false;
    }
    aura_fs_sync_parent_dir(partPath.c_str());

    if (!SafeCommitPartFile(partPath, destPath, outError, false)) {
        if (ownsPartFile) std::remove(partPath.c_str());
        return false;
    }
    return true;
#else
    (void)destPath; (void)cb; (void)shouldCancel;
    outError = "Download requires 3DS runtime";
    return false;
#endif
}

}  // namespace aura3ds
