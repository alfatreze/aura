#include "aura3ds/qr_scanner.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>

#ifdef __3DS__
#include <3ds.h>
extern "C" {
#include "quirc.h"
}
#endif

namespace aura3ds {

std::vector<std::string> ParseQrInstallUrls(std::string_view payload) {
    std::vector<std::string> urls;
    size_t pos = 0;
    while (pos < payload.size()) {
        size_t end = payload.find_first_of("\r\n", pos);
        if (end == std::string_view::npos) end = payload.size();

        std::string_view line = payload.substr(pos, end - pos);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front()))) line.remove_prefix(1);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.remove_suffix(1);

        auto startsWithCI = [](std::string_view sv, std::string_view prefix) {
            if (sv.size() < prefix.size()) return false;
            for (size_t i = 0; i < prefix.size(); ++i) {
                if (std::tolower(static_cast<unsigned char>(sv[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) {
                    return false;
                }
            }
            return true;
        };

        if (startsWithCI(line, "http://") || startsWithCI(line, "https://")) {
            urls.emplace_back(line);
        }
        pos = end + 1;
    }
    return urls;
}

QrCameraScanner::~QrCameraScanner() {
    Stop();
}

bool QrCameraScanner::Start() {
#ifdef __3DS__
    if (_active) return true;
    if (R_FAILED(camInit())) return false;

    u32 maxBytes = 0;
    if (R_FAILED(CAMU_SetSize(SELECT_OUT1, SIZE_CTR_TOP_LCD, CONTEXT_A)) ||
        R_FAILED(CAMU_SetOutputFormat(SELECT_OUT1, OUTPUT_RGB_565, CONTEXT_A)) ||
        R_FAILED(CAMU_SetFrameRate(SELECT_OUT1, FRAME_RATE_15)) ||
        R_FAILED(CAMU_SetTrimming(PORT_CAM1, false)) ||
        R_FAILED(CAMU_GetMaxBytes(&maxBytes, kWidth, kHeight)) ||
        R_FAILED(CAMU_SetTransferBytes(PORT_CAM1, maxBytes, kWidth, kHeight)) ||
        R_FAILED(CAMU_Activate(SELECT_OUT1))) {
        camExit();
        return false;
    }

    _frameBuf = static_cast<uint16_t*>(std::malloc(kWidth * kHeight * sizeof(uint16_t)));
    struct quirc* q = quirc_new();
    if (!_frameBuf || !q || quirc_resize(q, kWidth, kHeight) < 0) {
        if (q) quirc_destroy(q);
        std::free(_frameBuf);
        _frameBuf = nullptr;
        CAMU_Activate(SELECT_NONE);
        camExit();
        return false;
    }

    _quirc = q;
    _transferBytes = maxBytes;
    _recvEvent = 0;

    CAMU_ClearBuffer(PORT_CAM1);
    CAMU_StartCapture(PORT_CAM1);
    Handle evt = 0;
    if (R_FAILED(CAMU_SetReceiving(&evt, _frameBuf, PORT_CAM1, kWidth * kHeight * 2, static_cast<s16>(_transferBytes)))) {
        Stop();
        return false;
    }
    _recvEvent = evt;
    _active = true;
    return true;
#else
    return false;
#endif
}

void QrCameraScanner::Stop() {
#ifdef __3DS__
    if (_recvEvent != 0) {
        svcCloseHandle(static_cast<Handle>(_recvEvent));
        _recvEvent = 0;
    }
    if (_active) {
        CAMU_StopCapture(PORT_CAM1);
        CAMU_Activate(SELECT_NONE);
        camExit();
        _active = false;
    }
    if (_quirc) {
        quirc_destroy(static_cast<struct quirc*>(_quirc));
        _quirc = nullptr;
    }
    if (_frameBuf) {
        std::free(_frameBuf);
        _frameBuf = nullptr;
    }
#endif
}

bool QrCameraScanner::PollFrame(std::string& outPayload) {
#ifdef __3DS__
    if (!_active || _recvEvent == 0 || !_frameBuf || !_quirc) return false;

    Result waitRes = svcWaitSynchronization(static_cast<Handle>(_recvEvent), 0);
    if (R_FAILED(waitRes)) return false;

    svcCloseHandle(static_cast<Handle>(_recvEvent));
    _recvEvent = 0;

    struct quirc* q = static_cast<struct quirc*>(_quirc);
    int qw = 0, qh = 0;
    uint8_t* gray = quirc_begin(q, &qw, &qh);
    if (gray && qw == kWidth && qh == kHeight) {
        const size_t pxCount = static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight);
        for (size_t i = 0; i < pxCount; ++i) {
            uint16_t p = _frameBuf[i];
            uint8_t r = static_cast<uint8_t>(((p >> 11) & 0x1F) << 3);
            uint8_t g = static_cast<uint8_t>(((p >> 5) & 0x3F) << 2);
            uint8_t b = static_cast<uint8_t>((p & 0x1F) << 3);
            gray[i] = static_cast<uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
        }
    }
    quirc_end(q);

    bool decoded = false;
    int count = quirc_count(q);
    for (int i = 0; i < count; ++i) {
        struct quirc_code code{};
        struct quirc_data data{};
        quirc_extract(q, i, &code);
        if (quirc_decode(&code, &data) == QUIRC_SUCCESS && data.payload_len > 0) {
            outPayload.assign(reinterpret_cast<const char*>(data.payload), static_cast<size_t>(data.payload_len));
            decoded = true;
            break;
        }
    }

    if (!decoded) {
        Handle evt = 0;
        if (R_SUCCEEDED(CAMU_SetReceiving(&evt, _frameBuf, PORT_CAM1, kWidth * kHeight * 2, static_cast<s16>(_transferBytes)))) {
            _recvEvent = evt;
        }
    }
    return decoded;
#else
    (void)outPayload;
    return false;
#endif
}

}  // namespace aura3ds
