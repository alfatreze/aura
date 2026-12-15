#include "aura3ds/net_receiver.hpp"

#include <algorithm>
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
    mkdir("sdmc:/_aura/covers", 0777);
    mkdir("sdmc:/_aura/covers/nds", 0777);
    if (kind == PushKind::ThemeJson) {
        size_t slash = destPath.find_last_of('/');
        if (slash != std::string::npos) {
            mkdir(destPath.substr(0, slash).c_str(), 0777);
        }
    }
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
    _runningCrc = 0;
    _activeDestPath.clear();
}

bool AuraLensPushServer::Start(uint16_t port) {
#ifdef __3DS__
    if (_listenFd >= 0) return true;
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (fd < 0) return false;

    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(fd, 1) != 0) {
        close(fd);
        return false;
    }

    _listenFd = fd;
    u32 ip = static_cast<u32>(gethostid());
    struct in_addr ina{};
    ina.s_addr = ip;
    char ipBuf[32] = {};
    if (inet_ntop(AF_INET, &ina, ipBuf, sizeof(ipBuf))) {
        _localIp = ipBuf;
    }
    return true;
#else
    (void)port;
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
#endif
}

bool AuraLensPushServer::PollIncomingPush(ReceivedPush& outPush, InstallProgress& outProgress) {
#ifdef __3DS__
    if (_listenFd < 0) return false;

    if (_clientFd < 0) {
        int cfd = accept(_listenFd, nullptr, nullptr);
        if (cfd >= 0) {
            int flags = fcntl(cfd, F_GETFL, 0);
            fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
            _clientFd = cfd;
            _stage = RxStage::ReadingHeader;
            _hdrRead = 0;
            _nameRead = 0;
            _bytesWritten = 0;
            _runningCrc = 0;
            outProgress = InstallProgress{};
            outProgress.active = true;
            outProgress.title = "Aura Lens Push";
            outProgress.statusLine = "Connecting...";
        }
        return false;
    }

    if (_stage == RxStage::ReadingHeader) {
        ssize_t n = recv(_clientFd, _hdrBuf + _hdrRead, kPushHeaderSize - _hdrRead, 0);
        if (n > 0) {
            _hdrRead += static_cast<size_t>(n);
            if (_hdrRead == kPushHeaderSize) {
                if (!DecodePushHeader(_hdrBuf, _header)) {
                    CloseClient("ERR:Invalid AURA header\n");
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
                _activeDestPath = ResolvePushDestination(_header.kind, safeName);
                EnsurePushParentDirs(_header.kind, _activeDestPath);
                _outFile = std::fopen(_activeDestPath.c_str(), "wb");
                if (!_outFile) {
                    CloseClient("ERR:Failed creating SD file\n");
                    return false;
                }
                _stage = RxStage::ReadingPayload;
                outProgress.active = true;
                outProgress.bytesTotal = _header.payloadSize;
                outProgress.title = safeName;
                outProgress.statusLine = "Receiving from Aura Lens...";
            }
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            CloseClient(nullptr);
        }
        return false;
    }

    if (_stage == RxStage::ReadingPayload) {
        u8 buf[16384];
        size_t toRead = static_cast<size_t>(std::min<uint64_t>(sizeof(buf), _header.payloadSize - _bytesWritten));
        ssize_t n = recv(_clientFd, buf, toRead, 0);
        if (n > 0) {
            std::fwrite(buf, 1, static_cast<size_t>(n), static_cast<FILE*>(_outFile));
            _runningCrc = Crc32Update(_runningCrc, buf, static_cast<size_t>(n));
            _bytesWritten += static_cast<uint64_t>(n);

            outProgress.active = true;
            outProgress.bytesDone = _bytesWritten;
            outProgress.bytesTotal = _header.payloadSize;
            outProgress.percent = static_cast<uint8_t>((_bytesWritten * 100ULL) / _header.payloadSize);
            outProgress.statusLine = "Receiving from Aura Lens...";

            if (_bytesWritten == _header.payloadSize) {
                if (_runningCrc != _header.crc32) {
                    std::string badPath = _activeDestPath;
                    CloseClient("ERR:CRC32 mismatch\n");
                    std::remove(badPath.c_str());
                    outProgress.active = false;
                    outProgress.failed = true;
                    outProgress.statusLine = "Transfer CRC error";
                    return false;
                }

                outPush.kind = _header.kind;
                outPush.autoInstallDelete = (_header.flags & kPushFlagAutoInstallDelete) != 0;
                outPush.filename = _nameBuf;
                outPush.savedPath = _activeDestPath;
                outPush.bytesWritten = _bytesWritten;
                CloseClient("OK\n");
                return true;
            }
        } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            std::string partial = _activeDestPath;
            CloseClient("ERR:Truncated transfer\n");
            if (!partial.empty()) std::remove(partial.c_str());
        }
    }
    return false;
#else
    (void)outPush; (void)outProgress;
    return false;
#endif
}

bool DownloadUrlToCia(const std::string& url, const std::string& destPath, const InstallProgressCallback& cb, std::string& outError) {
#ifdef __3DS__
    mkdir("sdmc:/cias", 0777);
    CURL* curl = curl_easy_init();
    if (!curl) {
        outError = "curl_easy_init failed";
        return false;
    }
    FILE* f = std::fopen(destPath.c_str(), "wb");
    if (!f) {
        curl_easy_cleanup(curl);
        outError = "Cannot open destination .cia";
        return false;
    }

    auto writeCb = +[](void* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
        return std::fwrite(ptr, size, nmemb, static_cast<FILE*>(userdata));
    };

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, f);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);

    if (cb) {
        InstallProgress p;
        p.active = true;
        p.percent = 25;
        p.title = destPath;
        p.statusLine = "Fetching remote .cia...";
        cb(p);
    }

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    std::fclose(f);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || (httpCode >= 400 && httpCode != 0)) {
        std::remove(destPath.c_str());
        outError = (res != CURLE_OK) ? curl_easy_strerror(res) : ("HTTP " + std::to_string(httpCode));
        return false;
    }
    return true;
#else
    (void)url; (void)destPath; (void)cb;
    outError = "Download requires 3DS runtime";
    return false;
#endif
}

}  // namespace aura3ds
