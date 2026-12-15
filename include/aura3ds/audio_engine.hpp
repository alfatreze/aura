#pragma once

#include <cstdint>
#include <vector>

namespace aura3ds {

inline constexpr int kAuraAudioSampleRate = 22050;

/// @brief Procedural PCM16 generators (zero external copyrighted audio; host-testable).
std::vector<int16_t> GenerateFocusTickPcm16();
std::vector<int16_t> GenerateDrawerWhooshPcm16();
std::vector<int16_t> GenerateGiftChimePcm16();
std::vector<int16_t> GenerateAmbientBgmPcm16();

/// @brief Hardware 3DS NDSP audio engine for tactile UI chimes + gentle looping theme BGM.
class AuraAudioEngine {
public:
    AuraAudioEngine() = default;
    ~AuraAudioEngine() { Shutdown(); }

    bool Init(bool muted, bool bgmEnabled);
    void Shutdown();

    bool IsAvailable() const { return _available; }
    bool IsMuted() const { return _muted; }

    void SetMuted(bool muted);
    void SetBgmEnabled(bool enabled);

    void PlayFocusTick();
    void PlayDrawerWhoosh();
    void PlayGiftChime();

private:
    bool _available = false;
    bool _muted = false;
    bool _bgmEnabled = true;

#ifdef __3DS__
    int16_t* _tickBuf = nullptr;
    int16_t* _whooshBuf = nullptr;
    int16_t* _giftBuf = nullptr;
    int16_t* _bgmBuf = nullptr;
    uint32_t _tickSamples = 0;
    uint32_t _whooshSamples = 0;
    uint32_t _giftSamples = 0;
    uint32_t _bgmSamples = 0;

    void StartBgmIfWanted();
    void StopBgm();
    void TriggerSfxChannel(int16_t* buf, uint32_t samples, float gain);
#endif
};

}  // namespace aura3ds
