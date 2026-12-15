#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aura3ds {

/// @brief Splits a decoded QR payload into valid HTTP/HTTPS install URLs.
std::vector<std::string> ParseQrInstallUrls(std::string_view payload);

/// @brief Non-blocking 3DS outer camera QR scanner powered by CAMU + quirc.
class QrCameraScanner {
public:
    static constexpr int kWidth = 400;
    static constexpr int kHeight = 240;

    QrCameraScanner() = default;
    ~QrCameraScanner();

    bool Start();
    void Stop();
    bool IsActive() const { return _active; }

    /// @brief Polls CAMU transfer event (0-timeout); returns true when a QR payload is decoded.
    bool PollFrame(std::string& outPayload);

    /// @brief Latest 400x240 RGB565 frame buffer (for Top Screen viewfinder preview).
    const uint16_t* FrameRgb565() const { return _frameBuf; }

private:
    bool _active = false;
    uint16_t* _frameBuf = nullptr;
#ifdef __3DS__
    void* _quirc = nullptr;
    uint32_t _recvEvent = 0;
    uint32_t _transferBytes = 0;
#endif
};

}  // namespace aura3ds
