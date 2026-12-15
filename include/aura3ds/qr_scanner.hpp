#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace aura3ds {

struct ParsedHttpsUrl {
    std::string normalizedUrl;
    std::string host;
    std::string origin;
    uint16_t port = 443;
    std::string pathAndQuery;
};

/// @brief Strict RFC-3986 HTTPS URL parser: rejects whitespace, control chars, '\',
///        '@' userinfo, empty/trailing-dot host, invalid ports (must be 1..65535), unclosed '[' IPv6.
bool ParseHttpsUrlStrict(std::string_view rawUrl, ParsedHttpsUrl& out, std::string& outRejectReason);

struct QrInstallRequest {
    std::string url;
    std::string expectedSha256Hex;
    std::string displayHost;
    std::string origin;
    std::string filename;
};

/// @brief Parses a decoded QR payload into an HTTPS URL with an explicit 64-hex SHA-256 pin.
bool ParseQrInstallRequest(std::string_view payload, QrInstallRequest& outReq, std::string& outRejectReason);

struct CameraSessionOps {
    bool (*camInit)(void* ctx) = nullptr;
    void (*camExit)(void* ctx) = nullptr;
    bool (*configureAndActivate)(void* ctx) = nullptr;
    void (*deactivate)(void* ctx) = nullptr;
    bool (*startCapture)(void* ctx) = nullptr;
    void (*stopCapture)(void* ctx) = nullptr;
    bool (*setReceiving)(void* ctx, uint32_t& outEventHandle, uint16_t* frameBuf) = nullptr;
    void (*closeEvent)(void* ctx, uint32_t eventHandle) = nullptr;
    bool (*waitEvent)(void* ctx, uint32_t eventHandle) = nullptr;
    void* (*allocQuirc)(void* ctx, int w, int h) = nullptr;
    void (*freeQuirc)(void* ctx, void* q) = nullptr;
    uint16_t* (*allocFrameBuf)(void* ctx, size_t pixelCount) = nullptr;
    void (*freeFrameBuf)(void* ctx, uint16_t* buf) = nullptr;
};

/// @brief Host-testable deterministic camera resource lifecycle state machine (RAII cleanup on every path).
struct CameraSessionState {
    bool camInited = false;
    bool camActivated = false;
    bool capturing = false;
    bool active = false;
    uint32_t recvEvent = 0;
    void* quirc = nullptr;
    uint16_t* frameBuf = nullptr;

    bool Start(const CameraSessionOps& ops, void* ctx, int w, int h);
    void Stop(const CameraSessionOps& ops, void* ctx);
    bool RearmReceiving(const CameraSessionOps& ops, void* ctx);
};

/// @brief Non-blocking 3DS outer camera QR scanner powered by CAMU + quirc.
class QrCameraScanner {
public:
    static constexpr int kWidth = 400;
    static constexpr int kHeight = 240;

    QrCameraScanner() = default;
    ~QrCameraScanner();

    bool Start();
    void Stop();
    bool IsActive() const { return _session.active; }

    /// @brief Polls CAMU transfer event (0-timeout); returns true when a QR payload is decoded.
    bool PollFrame(std::string& outPayload);

    /// @brief Latest 400x240 RGB565 frame buffer (for Top Screen viewfinder preview).
    const uint16_t* FrameRgb565() const { return _session.frameBuf; }

private:
    CameraSessionState _session{};
#ifdef __3DS__
    uint32_t _transferBytes = 0;
#endif
};

}  // namespace aura3ds
