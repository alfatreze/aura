#include "aura3ds/qr_scanner.hpp"
#include "aura3ds/push_protocol.hpp"

#include <array>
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
namespace {

bool StartsWithCaseInsensitive(std::string_view sv, std::string_view prefix) {
    if (sv.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(sv[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

std::string_view TrimAscii(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

std::string ExtractJsonField(std::string_view json, std::string_view key) {
    std::string needle = "\"" + std::string(key) + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return {};
    size_t colon = json.find(':', pos + needle.size());
    if (colon == std::string_view::npos) return {};
    size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string_view::npos) return {};
    size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string_view::npos) return {};
    return std::string(json.substr(q1 + 1, q2 - q1 - 1));
}

std::string ExtractHostFromHttpsUrl(std::string_view url) {
    size_t start = 8;  // strlen("https://")
    size_t end = url.find_first_of("/:?#", start);
    if (end == std::string_view::npos) end = url.size();
    return std::string(url.substr(start, end - start));
}

std::string ExtractFilenameFromUrl(std::string_view url) {
    size_t q = url.find_first_of("?#");
    std::string_view clean = (q == std::string_view::npos) ? url : url.substr(0, q);
    size_t slash = clean.find_last_of('/');
    if (slash == std::string_view::npos || slash + 1 >= clean.size()) {
        return "qr_install.cia";
    }
    std::string_view tail = clean.substr(slash + 1);
    std::string safe;
    if (!SanitizePushFilename(tail, safe)) {
        return "qr_install.cia";
    }
    return safe;
}

bool TryExtractSha256Token(std::string_view text, std::string& outHex) {
    auto tryPos = [&](size_t pos) -> bool {
        if (pos == std::string_view::npos || pos + 64 > text.size()) return false;
        std::string_view cand = text.substr(pos, 64);
        std::array<uint8_t, 32> parsed{};
        if (!ParseHexSha256(cand, parsed)) return false;
        outHex = Sha256ToHex(parsed);
        return true;
    };

    const char* prefixes[] = {"sha256=", "sha256:", "SHA256=", "SHA256:"};
    for (const char* pfx : prefixes) {
        size_t pos = text.find(pfx);
        if (pos != std::string_view::npos && tryPos(pos + std::strlen(pfx))) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool ParseQrInstallRequest(std::string_view payload, QrInstallRequest& outReq, std::string& outRejectReason) {
    outReq = QrInstallRequest{};
    std::string_view trimmed = TrimAscii(payload);
    if (trimmed.empty()) {
        outRejectReason = "QR payload is empty";
        return false;
    }

    std::string rawUrl;
    std::string shaHex;

    if (trimmed.front() == '{') {
        rawUrl = ExtractJsonField(trimmed, "url");
        std::string jsha = ExtractJsonField(trimmed, "sha256");
        std::array<uint8_t, 32> parsed{};
        if (ParseHexSha256(jsha, parsed)) {
            shaHex = Sha256ToHex(parsed);
        }
    } else {
        size_t pos = 0;
        while (pos < trimmed.size()) {
            size_t end = trimmed.find_first_of("\r\n", pos);
            if (end == std::string_view::npos) end = trimmed.size();
            std::string_view line = TrimAscii(trimmed.substr(pos, end - pos));
            if (rawUrl.empty() &&
                (StartsWithCaseInsensitive(line, "https://") || StartsWithCaseInsensitive(line, "http://"))) {
                rawUrl = std::string(line);
                TryExtractSha256Token(line, shaHex);
            } else if (shaHex.empty()) {
                TryExtractSha256Token(line, shaHex);
                std::array<uint8_t, 32> parsed{};
                if (shaHex.empty() && ParseHexSha256(line, parsed)) {
                    shaHex = Sha256ToHex(parsed);
                }
            }
            pos = end + 1;
        }
    }

    if (rawUrl.empty()) {
        outRejectReason = "QR has no URL";
        return false;
    }
    if (StartsWithCaseInsensitive(rawUrl, "http://")) {
        outRejectReason = "Insecure HTTP blocked (HTTPS + SHA-256 required)";
        return false;
    }
    if (!StartsWithCaseInsensitive(rawUrl, "https://")) {
        outRejectReason = "QR URL must use https://";
        return false;
    }
    if (shaHex.empty()) {
        outRejectReason = "Unpinned QR URL blocked (SHA-256 required)";
        return false;
    }

    // Canonicalize scheme to lowercase https:// and strip #fragment before curl fetch.
    std::string cleanUrl = "https://" + rawUrl.substr(8);
    size_t frag = cleanUrl.find('#');
    if (frag != std::string::npos) {
        cleanUrl = cleanUrl.substr(0, frag);
    }

    outReq.displayHost = ExtractHostFromHttpsUrl(cleanUrl);
    if (outReq.displayHost.empty()) {
        outRejectReason = "Malformed HTTPS host in QR URL";
        return false;
    }
    outReq.filename = ExtractFilenameFromUrl(cleanUrl);
    outReq.url = std::move(cleanUrl);
    outReq.expectedSha256Hex = std::move(shaHex);
    outRejectReason.clear();
    return true;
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
