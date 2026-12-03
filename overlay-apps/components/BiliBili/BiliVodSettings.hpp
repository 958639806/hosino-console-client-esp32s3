// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>

namespace esp_brookesia::apps::bili {
constexpr int VodFrameRates[]={12,15,20,24,30};
constexpr int VodVideoRates[]={0,800,1200,1800,2500,3500};
constexpr int VodAudioRates[]={176,353,706};

enum class VodSupport : uint8_t { Unknown, Legacy, Available };

struct VodSettings {
    uint16_t video_kbps=1200, audio_kbps=353;
    uint8_t profile=1, frame_rate=20;

    bool valid() const {
        return profile<=1&&
            std::find(std::begin(VodFrameRates),std::end(VodFrameRates),frame_rate)!=std::end(VodFrameRates)&&
            std::find(std::begin(VodVideoRates),std::end(VodVideoRates),video_kbps)!=std::end(VodVideoRates)&&
            std::find(std::begin(VodAudioRates),std::end(VodAudioRates),audio_kbps)!=std::end(VodAudioRates);
    }
    unsigned audioSampleRate() const {
        return audio_kbps==176?11025U:audio_kbps==353?22050U:44100U;
    }
    bool operator==(const VodSettings &other) const {
        return profile==other.profile&&frame_rate==other.frame_rate&&video_kbps==other.video_kbps&&audio_kbps==other.audio_kbps;
    }
    bool operator!=(const VodSettings &other) const { return !(*this==other); }
};
static_assert(sizeof(VodSettings)==6);
} // namespace esp_brookesia::apps::bili
