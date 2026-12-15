#include "aura3ds/qr_scanner.hpp"
#include "aura3ds/push_protocol.hpp"

#include <algorithm>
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

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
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

std::string ExtractFilenameFromUrl(std::string_view url) {
    size_t q = url.find_first_of("?#");
    std::string_view clean = (q == std::string_view::npos) ? url : url.substr(0, q);
    size_t slash = clean.find_last_of('/', clean.size());
    if (slash == std::string_view::npos || slash < 8 || slash + 1 >= clean.size()) {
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

#ifdef __3DS__
struct LibctruCamCtx {
    uint32_t transferBytes = 0;
    int width = QrCameraScanner::kWidth;
    int height = QrCameraScanner::kHeight;
};

bool CtrCamInit(void*) {
    return R_SUCCEEDED(camInit());
}
void CtrCamExit(void*) {
    camExit();
}
bool CtrCamConfigureAndActivate(void* vctx) {
    auto* c = static_cast<LibctruCamCtx*>(vctx);
    u32 maxBytes = 0;
    if (R_FAILED(CAMU_SetSize(SELECT_OUT1, SIZE_CTR_TOP_LCD, CONTEXT_A)) ||
        R_FAILED(CAMU_SetOutputFormat(SELECT_OUT1, OUTPUT_RGB_565, CONTEXT_A)) ||
        R_FAILED(CAMU_SetFrameRate(SELECT_OUT1, FRAME_RATE_15)) ||
        R_FAILED(CAMU_SetTrimming(PORT_CAM1, false)) ||
        R_FAILED(CAMU_GetMaxBytes(&maxBytes, c->width, c->height)) ||
        R_FAILED(CAMU_SetTransferBytes(PORT_CAM1, maxBytes, c->width, c->height)) ||
        R_FAILED(CAMU_Activate(SELECT_OUT1))) {
        return false;
    }
    c->transferBytes = maxBytes;
    return true;
}
void CtrCamDeactivate(void*) {
    CAMU_Activate(SELECT_NONE);
}
bool CtrCamStartCapture(void*) {
    CAMU_ClearBuffer(PORT_CAM1);
    return R_SUCCEEDED(CAMU_StartCapture(PORT_CAM1));
}
void CtrCamStopCapture(void*) {
    CAMU_StopCapture(PORT_CAM1);
}
bool CtrCamSetReceiving(void* vctx, uint32_t& outEventHandle, uint16_t* frameBuf) {
    auto* c = static_cast<LibctruCamCtx*>(vctx);
    Handle evt = 0;
    if (R_FAILED(CAMU_SetReceiving(
            &evt,
            frameBuf,
            PORT_CAM1,
            static_cast<u32>(c->width * c->height * 2),
            static_cast<s16>(c->transferBytes)))) {
        return false;
    }
    outEventHandle = static_cast<uint32_t>(evt);
    return outEventHandle != 0;
}
void CtrCamCloseEvent(void*, uint32_t eventHandle) {
    if (eventHandle != 0) {
        svcCloseHandle(static_cast<Handle>(eventHandle));
    }
}
bool CtrCamWaitEvent(void*, uint32_t eventHandle) {
    return eventHandle != 0 && R_SUCCEEDED(svcWaitSynchronization(static_cast<Handle>(eventHandle), 0));
}
void* CtrAllocQuirc(void*, int w, int h) {
    struct quirc* q = quirc_new();
    if (!q) return nullptr;
    if (quirc_resize(q, w, h) < 0) {
        quirc_destroy(q);
        return nullptr;
    }
    return q;
}
void CtrFreeQuirc(void*, void* q) {
    if (q) quirc_destroy(static_cast<struct quirc*>(q));
}
uint16_t* CtrAllocFrameBuf(void*, size_t pixelCount) {
    return static_cast<uint16_t*>(std::malloc(pixelCount * sizeof(uint16_t)));
}
void CtrFreeFrameBuf(void*, uint16_t* buf) {
    std::free(buf);
}

constexpr CameraSessionOps kCtrCameraOps{
    CtrCamInit,
    CtrCamExit,
    CtrCamConfigureAndActivate,
    CtrCamDeactivate,
    CtrCamStartCapture,
    CtrCamStopCapture,
    CtrCamSetReceiving,
    CtrCamCloseEvent,
    CtrCamWaitEvent,
    CtrAllocQuirc,
    CtrFreeQuirc,
    CtrAllocFrameBuf,
    CtrFreeFrameBuf,
};
#endif

}  // namespace

bool ParseHttpsUrlStrict(std::string_view rawUrl, ParsedHttpsUrl& out, std::string& outRejectReason) {
    out = ParsedHttpsUrl{};
    outRejectReason.clear();

    if (rawUrl.empty() || rawUrl.size() > 2048) {
        outRejectReason = "URL is empty or too long";
        return false;
    }

    for (unsigned char ch : rawUrl) {
        if (ch <= 0x20u || ch >= 0x7Fu || std::isspace(ch)) {
            outRejectReason = "URL contains invalid whitespace or control characters";
            return false;
        }
        if (ch == '\\') {
            outRejectReason = "URL contains invalid backslash";
            return false;
        }
    }

    if (StartsWithCaseInsensitive(rawUrl, "http://")) {
        outRejectReason = "Insecure HTTP blocked (HTTPS + SHA-256 required)";
        return false;
    }
    if (!StartsWithCaseInsensitive(rawUrl, "https://")) {
        outRejectReason = "URL must use https://";
        return false;
    }

    std::string_view body = rawUrl.substr(8);
    size_t fragPos = body.find('#');
    if (fragPos != std::string_view::npos) {
        body = body.substr(0, fragPos);
    }

    size_t pathStart = body.find_first_of("/?");
    std::string_view authority = (pathStart == std::string_view::npos) ? body : body.substr(0, pathStart);
    std::string_view rest = (pathStart == std::string_view::npos) ? std::string_view{} : body.substr(pathStart);

    if (authority.empty()) {
        outRejectReason = "Malformed HTTPS host in URL";
        return false;
    }
    if (authority.find('@') != std::string_view::npos) {
        outRejectReason = "Userinfo (@) not permitted in URL authority";
        return false;
    }

    std::string canonHost;
    uint16_t port = 443;
    bool hasExplicitPort = false;
    std::string_view portStr;

    if (authority.front() == '[') {
        size_t closeBr = authority.find(']');
        if (closeBr == std::string_view::npos) {
            outRejectReason = "Unclosed IPv6 bracket in URL";
            return false;
        }
        std::string_view inner = authority.substr(1, closeBr - 1);
        if (inner.empty() || inner.find(':') == std::string_view::npos) {
            outRejectReason = "Invalid IPv6 address in URL";
            return false;
        }
        for (char c : inner) {
            bool okChar = (c >= '0' && c <= '9') ||
                          (c >= 'a' && c <= 'f') ||
                          (c >= 'A' && c <= 'F') ||
                          c == ':' || c == '.';
            if (!okChar) {
                outRejectReason = "Invalid IPv6 character in URL";
                return false;
            }
        }
        canonHost = "[" + ToLowerAscii(inner) + "]";
        std::string_view suffix = authority.substr(closeBr + 1);
        if (!suffix.empty()) {
            if (suffix.front() != ':') {
                outRejectReason = "Invalid trailing characters after IPv6 host";
                return false;
            }
            hasExplicitPort = true;
            portStr = suffix.substr(1);
        }
    } else {
        if (authority.find(']') != std::string_view::npos) {
            outRejectReason = "Unexpected ']' in URL host";
            return false;
        }
        size_t colon = authority.find(':');
        std::string_view hostPart = authority;
        if (colon != std::string_view::npos) {
            hostPart = authority.substr(0, colon);
            portStr = authority.substr(colon + 1);
            hasExplicitPort = true;
            if (portStr.find(':') != std::string_view::npos) {
                outRejectReason = "Multiple colons in non-bracketed URL host";
                return false;
            }
        }
        if (hostPart.empty() || hostPart.size() > 253) {
            outRejectReason = "Empty or oversized URL host";
            return false;
        }
        if (hostPart.front() == '.' || hostPart.back() == '.' ||
            hostPart.find("..") != std::string_view::npos) {
            outRejectReason = "Invalid leading/trailing/double dot in URL host";
            return false;
        }
        for (char c : hostPart) {
            bool okChar = (c >= '0' && c <= '9') ||
                          (c >= 'a' && c <= 'z') ||
                          (c >= 'A' && c <= 'Z') ||
                          c == '-' || c == '.';
            if (!okChar) {
                outRejectReason = "Invalid character in URL host";
                return false;
            }
        }
        canonHost = ToLowerAscii(hostPart);
    }

    if (hasExplicitPort) {
        if (portStr.empty() || portStr.size() > 5) {
            outRejectReason = "Invalid URL port";
            return false;
        }
        uint32_t portVal = 0;
        for (char c : portStr) {
            if (c < '0' || c > '9') {
                outRejectReason = "Non-numeric URL port";
                return false;
            }
            portVal = portVal * 10u + static_cast<uint32_t>(c - '0');
        }
        if (portVal < 1u || portVal > 65535u) {
            outRejectReason = "URL port out of range (1..65535)";
            return false;
        }
        port = static_cast<uint16_t>(portVal);
    }

    out.host = canonHost;
    out.port = port;
    out.origin = "https://" + canonHost;
    if (hasExplicitPort && port != 443u) {
        out.origin += ":" + std::to_string(static_cast<unsigned>(port));
    }
    out.pathAndQuery = std::string(rest);
    out.normalizedUrl = "https://" + canonHost;
    if (hasExplicitPort) {
        out.normalizedUrl += ":" + std::to_string(static_cast<unsigned>(port));
    }
    out.normalizedUrl += out.pathAndQuery;
    return true;
}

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

    ParsedHttpsUrl parsedUrl;
    if (!ParseHttpsUrlStrict(rawUrl, parsedUrl, outRejectReason)) {
        return false;
    }
    if (shaHex.empty()) {
        outRejectReason = "Unpinned QR URL blocked (SHA-256 required)";
        return false;
    }

    outReq.displayHost = parsedUrl.host;
    outReq.origin = parsedUrl.origin;
    outReq.filename = ExtractFilenameFromUrl(parsedUrl.normalizedUrl);
    outReq.url = std::move(parsedUrl.normalizedUrl);
    outReq.expectedSha256Hex = std::move(shaHex);
    outRejectReason.clear();
    return true;
}

bool CameraSessionState::Start(const CameraSessionOps& ops, void* ctx, int w, int h) {
    if (active) return true;
    if (!ops.camInit || !ops.camExit || !ops.configureAndActivate || !ops.deactivate ||
        !ops.startCapture || !ops.stopCapture || !ops.setReceiving || !ops.closeEvent ||
        !ops.allocQuirc || !ops.freeQuirc || !ops.allocFrameBuf || !ops.freeFrameBuf) {
        return false;
    }

    if (!ops.camInit(ctx)) {
        Stop(ops, ctx);
        return false;
    }
    camInited = true;

    if (!ops.configureAndActivate(ctx)) {
        Stop(ops, ctx);
        return false;
    }
    camActivated = true;

    frameBuf = ops.allocFrameBuf(ctx, static_cast<size_t>(w) * static_cast<size_t>(h));
    if (!frameBuf) {
        Stop(ops, ctx);
        return false;
    }

    quirc = ops.allocQuirc(ctx, w, h);
    if (!quirc) {
        Stop(ops, ctx);
        return false;
    }

    if (!ops.startCapture(ctx)) {
        Stop(ops, ctx);
        return false;
    }
    capturing = true;

    uint32_t evt = 0;
    if (!ops.setReceiving(ctx, evt, frameBuf) || evt == 0) {
        Stop(ops, ctx);
        return false;
    }
    recvEvent = evt;
    active = true;
    return true;
}

void CameraSessionState::Stop(const CameraSessionOps& ops, void* ctx) {
    if (recvEvent != 0) {
        if (ops.closeEvent) ops.closeEvent(ctx, recvEvent);
        recvEvent = 0;
    }
    if (capturing) {
        if (ops.stopCapture) ops.stopCapture(ctx);
        capturing = false;
    }
    if (camActivated) {
        if (ops.deactivate) ops.deactivate(ctx);
        camActivated = false;
    }
    if (camInited) {
        if (ops.camExit) ops.camExit(ctx);
        camInited = false;
    }
    if (quirc) {
        if (ops.freeQuirc) ops.freeQuirc(ctx, quirc);
        quirc = nullptr;
    }
    if (frameBuf) {
        if (ops.freeFrameBuf) ops.freeFrameBuf(ctx, frameBuf);
        frameBuf = nullptr;
    }
    active = false;
}

bool CameraSessionState::RearmReceiving(const CameraSessionOps& ops, void* ctx) {
    if (!active || !ops.setReceiving || !frameBuf) {
        Stop(ops, ctx);
        return false;
    }
    uint32_t evt = 0;
    if (!ops.setReceiving(ctx, evt, frameBuf) || evt == 0) {
        Stop(ops, ctx);
        return false;
    }
    recvEvent = evt;
    return true;
}

QrCameraScanner::~QrCameraScanner() {
    Stop();
}

bool QrCameraScanner::Start() {
#ifdef __3DS__
    LibctruCamCtx ctx{_transferBytes, kWidth, kHeight};
    bool ok = _session.Start(kCtrCameraOps, &ctx, kWidth, kHeight);
    _transferBytes = ctx.transferBytes;
    return ok;
#else
    return false;
#endif
}

void QrCameraScanner::Stop() {
#ifdef __3DS__
    LibctruCamCtx ctx{_transferBytes, kWidth, kHeight};
    _session.Stop(kCtrCameraOps, &ctx);
    _transferBytes = 0;
#else
    _session = CameraSessionState{};
#endif
}

bool QrCameraScanner::PollFrame(std::string& outPayload) {
#ifdef __3DS__
    if (!_session.active || _session.recvEvent == 0 || !_session.frameBuf || !_session.quirc) {
        return false;
    }

    if (!CtrCamWaitEvent(nullptr, _session.recvEvent)) {
        return false;
    }

    CtrCamCloseEvent(nullptr, _session.recvEvent);
    _session.recvEvent = 0;

    struct quirc* q = static_cast<struct quirc*>(_session.quirc);
    int qw = 0, qh = 0;
    uint8_t* gray = quirc_begin(q, &qw, &qh);
    if (gray && qw == kWidth && qh == kHeight) {
        const size_t pxCount = static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight);
        for (size_t i = 0; i < pxCount; ++i) {
            uint16_t p = _session.frameBuf[i];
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
        LibctruCamCtx ctx{_transferBytes, kWidth, kHeight};
        if (!_session.RearmReceiving(kCtrCameraOps, &ctx)) {
            return false;
        }
    }
    return decoded;
#else
    (void)outPayload;
    return false;
#endif
}

}  // namespace aura3ds
