#include "aura3ds/audio_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

constexpr float kPi = 3.14159265f;

#ifdef __3DS__
ndspWaveBuf gSfxWaveBuf{};
ndspWaveBuf gBgmWaveBuf{};

int16_t* AllocLinearPcm16(const std::vector<int16_t>& src, uint32_t& outSamples) {
    outSamples = static_cast<uint32_t>(src.size());
    if (src.empty()) return nullptr;
    size_t bytes = src.size() * sizeof(int16_t);
    auto* ptr = static_cast<int16_t*>(linearAlloc(bytes));
    if (!ptr) {
        outSamples = 0;
        return nullptr;
    }
    std::memcpy(ptr, src.data(), bytes);
    DSP_FlushDataCache(ptr, bytes);
    return ptr;
}
#endif

}  // namespace

std::vector<int16_t> GenerateFocusTickPcm16() {
    const size_t n = (kAuraAudioSampleRate * 45) / 1000;  // 45 ms glass tick
    std::vector<int16_t> out(n, 0);
    for (size_t i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAuraAudioSampleRate);
        float env = std::exp(-t * 85.0f) * std::min(1.0f, t / 0.002f);
        float tone = 0.68f * std::sin(2.0f * kPi * 1174.66f * t) +
                     0.32f * std::sin(2.0f * kPi * 1760.0f * t);
        out[i] = static_cast<int16_t>(std::clamp(tone * env * 9000.0f, -32767.0f, 32767.0f));
    }
    return out;
}

std::vector<int16_t> GenerateDrawerWhooshPcm16() {
    const size_t n = (kAuraAudioSampleRate * 95) / 1000;  // 95 ms soft silky slide
    std::vector<int16_t> out(n, 0);
    uint32_t lcg = 0x27182818u;
    float lp = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        float u = static_cast<float>(i) / static_cast<float>(n);
        float env = std::sin(kPi * u);
        lcg = lcg * 1664525u + 1013904223u;
        float noise = static_cast<float>(static_cast<int32_t>(lcg >> 16) - 32768) / 32768.0f;
        lp = lp * 0.86f + noise * 0.14f;
        float sweep = 0.45f * std::sin(2.0f * kPi * (280.0f + 420.0f * u) * (static_cast<float>(i) / kAuraAudioSampleRate));
        out[i] = static_cast<int16_t>(std::clamp((lp * 0.7f + sweep * 0.3f) * env * 11000.0f, -32767.0f, 32767.0f));
    }
    return out;
}

std::vector<int16_t> GenerateGiftChimePcm16() {
    // 4-beat ascending pentatonic glass bell chime (~600 ms): F5 -> A5 -> C6 -> E6
    static constexpr float kNotes[4] = {698.46f, 880.00f, 1046.50f, 1318.51f};
    const size_t total = (kAuraAudioSampleRate * 600) / 1000;
    const size_t step = total / 4;
    std::vector<int16_t> out(total, 0);
    for (size_t i = 0; i < total; ++i) {
        float acc = 0.0f;
        for (size_t b = 0; b < 4; ++b) {
            size_t start = b * step;
            if (i < start) continue;
            float lt = static_cast<float>(i - start) / static_cast<float>(kAuraAudioSampleRate);
            float env = std::exp(-lt * 8.5f) * std::min(1.0f, lt / 0.004f);
            float f = kNotes[b];
            acc += env * (0.72f * std::sin(2.0f * kPi * f * lt) + 0.28f * std::sin(4.0f * kPi * f * lt));
        }
        out[i] = static_cast<int16_t>(std::clamp(acc * 6500.0f, -32767.0f, 32767.0f));
    }
    return out;
}

std::vector<int16_t> GenerateAmbientBgmPcm16() {
    // Seamless 3.0-second gentle looping warm ambient Fmaj9 pad (integer cycles at 3.0s!).
    const size_t n = kAuraAudioSampleRate * 3;
    // Frequencies that are exact integer multiples of 1/3 Hz -> clickless loop boundaries
    static constexpr float kHarmonics[4] = {175.0f, 220.0f, 262.0f, 330.0f};
    std::vector<int16_t> out(n, 0);
    for (size_t i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAuraAudioSampleRate);
        float swell = 0.72f + 0.28f * std::sin(2.0f * kPi * (t / 3.0f));
        float sum = 0.0f;
        for (int h = 0; h < 4; ++h) {
            sum += 0.22f * std::sin(2.0f * kPi * kHarmonics[h] * t);
        }
        out[i] = static_cast<int16_t>(std::clamp(sum * swell * 4200.0f, -32767.0f, 32767.0f));
    }
    return out;
}

bool AuraAudioEngine::Init(bool muted, bool bgmEnabled) {
    _muted = muted;
    _bgmEnabled = bgmEnabled;
#ifdef __3DS__
    if (R_FAILED(ndspInit())) {
        _available = false;
        return false;
    }
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    for (int ch = 0; ch < 2; ++ch) {
        ndspChnReset(ch);
        ndspChnSetInterp(ch, NDSP_INTERP_LINEAR);
        ndspChnSetRate(ch, static_cast<float>(kAuraAudioSampleRate));
        ndspChnSetFormat(ch, NDSP_FORMAT_MONO_PCM16);
    }

    _tickBuf = AllocLinearPcm16(GenerateFocusTickPcm16(), _tickSamples);
    _whooshBuf = AllocLinearPcm16(GenerateDrawerWhooshPcm16(), _whooshSamples);
    _giftBuf = AllocLinearPcm16(GenerateGiftChimePcm16(), _giftSamples);
    _bgmBuf = AllocLinearPcm16(GenerateAmbientBgmPcm16(), _bgmSamples);

    _available = true;
    if (!_muted && _bgmEnabled) {
        StartBgmIfWanted();
    }
    return true;
#else
    _available = false;
    return false;
#endif
}

void AuraAudioEngine::Shutdown() {
#ifdef __3DS__
    if (!_available) return;
    StopBgm();
    ndspChnWaveBufClear(0);
    ndspExit();
    if (_tickBuf) { linearFree(_tickBuf); _tickBuf = nullptr; }
    if (_whooshBuf) { linearFree(_whooshBuf); _whooshBuf = nullptr; }
    if (_giftBuf) { linearFree(_giftBuf); _giftBuf = nullptr; }
    if (_bgmBuf) { linearFree(_bgmBuf); _bgmBuf = nullptr; }
#endif
    _available = false;
}

#ifdef __3DS__
void AuraAudioEngine::StartBgmIfWanted() {
    if (!_available || _muted || !_bgmEnabled || !_bgmBuf || _bgmSamples == 0) return;
    ndspChnWaveBufClear(1);
    float mix[12]{};
    mix[0] = 0.24f;
    mix[1] = 0.24f;
    ndspChnSetMix(1, mix);
    std::memset(&gBgmWaveBuf, 0, sizeof(gBgmWaveBuf));
    gBgmWaveBuf.data_pcm16 = _bgmBuf;
    gBgmWaveBuf.nsamples = _bgmSamples;
    gBgmWaveBuf.looping = true;
    ndspChnWaveBufAdd(1, &gBgmWaveBuf);
}

void AuraAudioEngine::StopBgm() {
    if (_available) {
        ndspChnWaveBufClear(1);
    }
}

void AuraAudioEngine::TriggerSfxChannel(int16_t* buf, uint32_t samples, float gain) {
    if (!_available || _muted || !buf || samples == 0) return;
    ndspChnWaveBufClear(0);
    float mix[12]{};
    mix[0] = gain;
    mix[1] = gain;
    ndspChnSetMix(0, mix);
    std::memset(&gSfxWaveBuf, 0, sizeof(gSfxWaveBuf));
    gSfxWaveBuf.data_pcm16 = buf;
    gSfxWaveBuf.nsamples = samples;
    gSfxWaveBuf.looping = false;
    ndspChnWaveBufAdd(0, &gSfxWaveBuf);
}
#endif

void AuraAudioEngine::SetMuted(bool muted) {
    _muted = muted;
#ifdef __3DS__
    if (_muted) {
        StopBgm();
        if (_available) ndspChnWaveBufClear(0);
    } else if (_bgmEnabled) {
        StartBgmIfWanted();
    }
#endif
}

void AuraAudioEngine::SetBgmEnabled(bool enabled) {
    _bgmEnabled = enabled;
#ifdef __3DS__
    if (!_bgmEnabled || _muted) StopBgm();
    else StartBgmIfWanted();
#endif
}

void AuraAudioEngine::PlayFocusTick() {
#ifdef __3DS__
    TriggerSfxChannel(_tickBuf, _tickSamples, 0.55f);
#endif
}

void AuraAudioEngine::PlayDrawerWhoosh() {
#ifdef __3DS__
    TriggerSfxChannel(_whooshBuf, _whooshSamples, 0.65f);
#endif
}

void AuraAudioEngine::PlayGiftChime() {
#ifdef __3DS__
    TriggerSfxChannel(_giftBuf, _giftSamples, 0.78f);
#endif
}

}  // namespace aura3ds
