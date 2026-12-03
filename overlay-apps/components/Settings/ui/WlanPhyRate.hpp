// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace esp_brookesia::apps::wlan_rate {

// ESP32-S3 receives one HT spatial stream. Units are tenths of a megabit/s.
constexpr unsigned rx_mbps_x10(unsigned mode, unsigned legacy, unsigned mcs,
                               bool wide, bool short_gi)
{
    constexpr unsigned bg[] = {10, 20, 55, 110, 0, 20, 55, 110,
                               480, 240, 120, 60, 540, 360, 180, 90};
    constexpr unsigned ht[2][2][8] = {
        {{65, 130, 195, 260, 390, 520, 585, 650}, {72, 144, 217, 289, 433, 578, 650, 722}},
        {{135, 270, 405, 540, 810, 1080, 1215, 1350}, {150, 300, 450, 600, 900, 1200, 1350, 1500}}
    };
    if (mode == 0 && legacy < 16) return bg[legacy];
    if (mode == 1 && mcs < 8) return ht[wide][short_gi][mcs];
    return 0;
}

inline bool downlink_data(const uint8_t *frame, unsigned bytes, const uint8_t *sta, const uint8_t *ap)
{
    // Only normal or QoS data frames from the associated AP addressed to this station.
    return bytes >= 28 && (frame[0] == 0x08 || frame[0] == 0x88) &&
           (frame[1] & 3) == 2 && !std::memcmp(frame + 4, sta, 6) && !std::memcmp(frame + 10, ap, 6);
}

// Space observations across different bursts instead of letting one AMPDU
// consume the whole sample. The Wi-Fi callback only appends; sorting is done
// on a snapshot in the settings worker after capture has stopped.
struct FrameRates {
    static constexpr unsigned Capacity = 31;
    std::array<uint16_t, Capacity> values{};
    uint32_t last_us = 0;
    unsigned count = 0;

    void add(unsigned rate, uint32_t timestamp_us)
    {
        if (!rate || count == Capacity || (count && uint32_t(timestamp_us - last_us) < 8000)) return;
        values[count++] = static_cast<uint16_t>(rate);
        last_us = timestamp_us;
    }

    unsigned median()
    {
        if (!count) return 0;
        std::sort(values.begin(), values.begin() + count);
        // Select an observed PHY, including for an even number of samples.
        return values[(count - 1) / 2];
    }
};

struct SampleWindow {
    FrameRates bulk, small;

    void add(unsigned rate, unsigned bytes, uint32_t timestamp_us)
    {
        (bytes >= 512 ? bulk : small).add(rate, timestamp_us);
    }
};

} // namespace esp_brookesia::apps::wlan_rate
