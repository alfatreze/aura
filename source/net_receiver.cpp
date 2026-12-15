#include "aura3ds/net_receiver.hpp"

#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#include <arpa/inet.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace aura3ds {

AuraLensPushServer::~AuraLensPushServer() {
    Stop();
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
#ifdef __3DS__
    if (_outFile) {
        std::fclose(static_cast<FILE*>(_outFile));
        _outFile = nullptr;
    }
    if (_clientFd >= 0) {
        close(_clientFd);
        _clientFd = -1;
    }
    if (_listenFd >= 0) {
        close(_listenFd);
        _listenFd = -1;
    }
#endif
}

bool AuraLensPushServer::PollIncomingCia(std::string& outSavedPath, InstallProgress& outProgress) {
#ifdef __3DS__
    if (_listenFd < 0) return false;

    if (_clientFd < 0) {
        int cfd = accept(_listenFd, nullptr, nullptr);
        if (cfd >= 0) {
            int flags = fcntl(cfd, F_GETFL, 0);
            fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
            _clientFd = cfd;
            _bytesWritten = 0;
            _expectedSize = 0;
            mkdir("sdmc:/cias", 0777);
            _activeDestPath = "sdmc:/cias/aura_lens_push.cia";
            _outFile = std::fopen(_activeDestPath.c_str(), "wb");
            outProgress = InstallProgress{};
            outProgress.active = true;
            outProgress.title = "Aura Lens Mac Push";
            outProgress.statusLine = "Receiving stream...";
        }
        return false;
    }

    u8 buf[16384];
    ssize_t n = recv(_clientFd, buf, sizeof(buf), 0);
    if (n > 0) {
        if (_outFile) {
            std::fwrite(buf, 1, static_cast<size_t>(n), static_cast<FILE*>(_outFile));
        }
        _bytesWritten += static_cast<uint64_t>(n);
        outProgress.active = true;
        outProgress.bytesDone = _bytesWritten;
        outProgress.percent = (_expectedSize > 0) ? static_cast<uint8_t>((_bytesWritten * 100ULL) / _expectedSize) : 50;
        outProgress.statusLine = "Receiving .cia from Aura Lens...";
        return false;
    }

    if (n == 0) {
        if (_outFile) {
            std::fclose(static_cast<FILE*>(_outFile));
            _outFile = nullptr;
        }
        close(_clientFd);
        _clientFd = -1;
        outSavedPath = _activeDestPath;
        return _bytesWritten > 0;
    }
    return false;
#else
    (void)outSavedPath; (void)outProgress;
    return false;
#endif
}

bool DownloadUrlToCia(const std::string& url, const std::string& destPath, const InstallProgressCallback& cb, std::string& outError) {
#ifdef __3DS__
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
    std::fclose(f);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        outError = curl_easy_strerror(res);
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
