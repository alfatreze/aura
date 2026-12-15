#include "aura3ds/net_receiver.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace aura3ds {
namespace {

#ifdef __3DS__
void EnsurePushParentDirs(PushKind kind, const std::string& destPath) {
    mkdir("sdmc:/cias", 0777);
    mkdir("sdmc:/roms", 0777);
    mkdir("sdmc:/roms/nds", 0777);
    mkdir("sdmc:/_aura", 0777);
    mkdir("sdmc:/_aura/themes", 0777);
    mkdir("sdmc:/_aura/effects", 0777);
    mkdir("sdmc:/_aura/covers", 0777);
    mkdir("sdmc:/_aura/covers/nds", 0777);
    if (kind == PushKind::ThemeJson || kind == PushKind::EffectJson || kind == PushKind::EffectSprite) {
        size_t slash = destPath.find_last_of('/');
        if (slash != std::string::npos) {
            mkdir(destPath.substr(0, slash).c_str(), 0777);
        }
    }
}

uint64_t QuerySdFreeBytes() {
    FS_ArchiveResource res{};
    if (R_FAILED(FSUSER_GetArchiveResource(&res, SYSTEM_MEDIATYPE_SD))) {
        return 0;
    }
    return static_cast<uint64_t>(res.clusterSize) * static_cast<uint64_t>(res.freeClusters);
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
    if (!_partPath.empty()) {
        std::remove(_partPath.c_str());
    }
    if (_clientFd >= 0) {
        if (replyLine) {
            send(_clientFd, replyLine, std::strlen(replyLine), 0);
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
    _pending = PendingIncomingPush{};
    _activeDestPath.clear();
    _partPath.clear();
}

bool AuraLensPushServer::Start(uint16_t port, std::string pairingCode, std::string modelLabel, uint32_t recvBufBytes) {
    if (!IsValidPairingCode(pairingCode)) return false;
#ifdef __3DS__
    if (_listenFd >= 0) return true;

    _tcpPort = port;
    _pairingCode = std::move(pairingCode);
    _modelLabel = modelLabel.empty() ? "Nintendo 3DS" : std::move(modelLabel);
    _recvBufBytes = std::max<uint32_t>(recvBufBytes, 64 * 1024);
    _nonceGuard.Reset();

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

bool AuraLensPushServer::ApprovePendingPush() {
#ifdef __3DS__
    if (_stage != RxStage::AwaitingApproval || _clientFd < 0) return false;
    EnsurePushParentDirs(_pending.kind, _pending.destPath);
    _partPath = _pending.destPath + ".part";
    _activeDestPath = _pending.destPath;

    // Refuse silent overwrite of existing packages/titles at commit/open boundary.
    const bool allowReplace = (_pending.kind == PushKind::EffectJson || _pending.kind == PushKind::EffectSprite);
    struct stat existing{};
    if (!allowReplace && stat(_activeDestPath.c_str(), &existing) == 0) {
        CloseClient("ERR:File already exists\n");
        return false;
    }

    _outFile = std::fopen(_partPath.c_str(), "wb");
    if (!_outFile) {
        CloseClient("ERR:Failed creating .part file\n");
        return false;
    }

    static constexpr const char kAccept[] = "ACCEPT\n";
    if (send(_clientFd, kAccept, sizeof(kAccept) - 1, 0) < 0) {
        CloseClient(nullptr);
        return false;
    }

    _sha256.Init();
    _bytesWritten = 0;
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

bool AuraLensPushServer::PollIncomingPush(ReceivedPush& outPush, InstallProgress& outProgress) {
#ifdef __3DS__
    if (_listenFd < 0) return false;

    PollUdpDiscovery();

    if (_clientFd < 0) {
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
                std::string safeName;
                if (!SanitizePushFilename(_nameBuf, safeName)) {
                    CloseClient("ERR:Invalid filename\n");
                    return false;
                }
                if (!VerifyPushV2Hmac(_hdrBuf, safeName, _pairingCode)) {
                    CloseClient("ERR:Invalid pairing code HMAC\n");
                    return false;
                }
                if (!_nonceGuard.CheckAndRecord(_header.nonce)) {
                    CloseClient("ERR:Replayed nonce\n");
                    return false;
                }

                std::string destPath = ResolvePushDestination(_header.kind, safeName);
                const bool allowReplace = (_header.kind == PushKind::EffectJson || _header.kind == PushKind::EffectSprite);
                struct stat existing{};
                if (!allowReplace && stat(destPath.c_str(), &existing) == 0) {
                    CloseClient("ERR:File already exists\n");
                    return false;
                }

                uint64_t sdFree = QuerySdFreeBytes();
                static constexpr uint64_t kHeadroom = 16ULL * 1024ULL * 1024ULL;
                if (sdFree > 0 && sdFree < _header.payloadSize + kHeadroom) {
                    CloseClient("ERR:Insufficient SD free space\n");
                    return false;
                }

                _pending = PendingIncomingPush{};
                _pending.kind = _header.kind;
                _pending.filename = safeName;
                _pending.destPath = destPath;
                _pending.titleId = _header.titleId;
                _pending.payloadSize = _header.payloadSize;
                _pending.expectedSha256 = _header.payloadSha256;
                _stage = RxStage::AwaitingApproval;

                outProgress.active = true;
                outProgress.title = safeName;
                outProgress.bytesTotal = _header.payloadSize;
                outProgress.statusLine = "Tap Accept on 3DS to receive...";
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
        u8 buf[32768];
        size_t toRead = static_cast<size_t>(std::min<uint64_t>(sizeof(buf), _header.payloadSize - _bytesWritten));
        ssize_t n = recv(_clientFd, buf, toRead, 0);
        if (n > 0) {
            size_t want = static_cast<size_t>(n);
            size_t wrote = std::fwrite(buf, 1, want, static_cast<FILE*>(_outFile));
            if (wrote != want) {
                CloseClient("ERR:SD write error during transfer\n");
                outProgress.active = false;
                outProgress.failed = true;
                outProgress.statusLine = "SD write error";
                return false;
            }
            _sha256.Update(buf, want);
            _bytesWritten += static_cast<uint64_t>(want);

            outProgress.active = true;
            outProgress.bytesDone = _bytesWritten;
            outProgress.bytesTotal = _header.payloadSize;
            outProgress.percent = static_cast<uint8_t>((_bytesWritten * 100ULL) / _header.payloadSize);
            outProgress.statusLine = "Receiving Push v2...";

            if (_bytesWritten == _header.payloadSize) {
                std::fclose(static_cast<FILE*>(_outFile));
                _outFile = nullptr;

                auto computed = _sha256.Final();
                if (!ConstantTimeEquals(computed.data(), _header.payloadSha256.data(), 32)) {
                    CloseClient("ERR:SHA256 mismatch\n");
                    outProgress.active = false;
                    outProgress.failed = true;
                    outProgress.statusLine = "Transfer SHA-256 mismatch";
                    return false;
                }

                std::string commitErr;
                const bool allowReplace = (_header.kind == PushKind::EffectJson || _header.kind == PushKind::EffectSprite);
                if (!SafeCommitPartFile(_partPath, _activeDestPath, commitErr, allowReplace)) {
                    CloseClient("ERR:Failed finalizing file\n");
                    outProgress.active = false;
                    outProgress.failed = true;
                    outProgress.statusLine = commitErr;
                    return false;
                }

                _partPath.clear();
                outPush.kind = _header.kind;
                outPush.filename = _pending.filename;
                outPush.savedPath = _activeDestPath;
                outPush.titleId = _header.titleId;
                outPush.bytesWritten = _bytesWritten;
                outPush.sha256Hex = Sha256ToHex(computed);
                CloseClient("OK\n");
                return true;
            }
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            CloseClient("ERR:Truncated transfer\n");
        }
    }
    return false;
#else
    (void)outPush; (void)outProgress;
    return false;
#endif
}

bool DownloadUrlToCia(
    const QrInstallRequest& req,
    const std::string& destPath,
    const InstallProgressCallback& cb,
    std::string& outError) {

    std::array<uint8_t, 32> expectedSha{};
    if (!ParseHexSha256(req.expectedSha256Hex, expectedSha)) {
        outError = "Missing or invalid SHA-256 pin";
        return false;
    }
    if (req.url.rfind("https://", 0) != 0) {
        outError = "Only HTTPS URLs are permitted";
        return false;
    }

#ifdef __3DS__
    mkdir("sdmc:/cias", 0777);

    struct stat existing{};
    if (stat(destPath.c_str(), &existing) == 0) {
        outError = "Target file already exists (refusing overwrite)";
        return false;
    }

    uint64_t sdFree = QuerySdFreeBytes();
    if (sdFree > 0 && sdFree < 32ULL * 1024ULL * 1024ULL) {
        outError = "Insufficient SD free space for download";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        outError = "curl_easy_init failed";
        return false;
    }

    const std::string partPath = destPath + ".part";
    FILE* f = std::fopen(partPath.c_str(), "wb");
    if (!f) {
        curl_easy_cleanup(curl);
        outError = "Cannot open .part file";
        return false;
    }

    struct StreamCtx {
        FILE* file = nullptr;
        Sha256 sha{};
        uint64_t totalBytes = 0;
        bool writeError = false;
        bool limitExceeded = false;
    };
    StreamCtx ctx;
    ctx.file = f;
    ctx.sha.Init();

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

    curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(kPushMaxPayloadBytes));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    // Strict TLS certificate validation against bundled Mozilla/macOS CA roots in RomFS.
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");

    if (cb) {
        InstallProgress p;
        p.active = true;
        p.percent = 20;
        p.title = req.filename;
        p.statusLine = "Verifying TLS & fetching .cia...";
        cb(p);
    }

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    std::fclose(f);
    curl_easy_cleanup(curl);

    if (ctx.limitExceeded || ctx.writeError || res != CURLE_OK || (httpCode >= 400 && httpCode != 0) || ctx.totalBytes == 0) {
        std::remove(partPath.c_str());
        if (ctx.limitExceeded) outError = "Payload exceeds 4 GiB limit";
        else if (ctx.writeError) outError = "SD write failure during download";
        else if (res != CURLE_OK) outError = curl_easy_strerror(res);
        else outError = "HTTP " + std::to_string(httpCode);
        return false;
    }

    auto actualSha = ctx.sha.Final();
    if (!ConstantTimeEquals(actualSha.data(), expectedSha.data(), 32)) {
        std::remove(partPath.c_str());
        outError = "Downloaded file failed SHA-256 verification";
        return false;
    }

    if (!SafeCommitPartFile(partPath, destPath, outError)) {
        std::remove(partPath.c_str());
        return false;
    }
    return true;
#else
    (void)destPath; (void)cb;
    outError = "Download requires 3DS runtime";
    return false;
#endif
}

}  // namespace aura3ds
