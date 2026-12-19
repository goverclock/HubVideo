#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace brls::ui_pcm {
using Samples = std::vector<int16_t>;

inline bool decodeDsp(const std::vector<uint8_t>& bytes, const uint16_t* coefficients,
                      int32_t previous, int32_t older, Samples& samples)
{
    if (bytes.size() < (samples.size() + 13) / 14 * 8) return false;
    for (size_t index = 0; index < samples.size(); ++index) {
        const size_t frame = (index / 14) * 8;
        const unsigned predictor = bytes[frame] >> 4;
        if (predictor >= 8) return false;
        const int scale = 1 << (bytes[frame] & 15);
        const int packed = bytes[frame + 1 + index % 14 / 2];
        int value = index % 2 ? packed & 15 : packed >> 4;
        if (value >= 8) value -= 16;
        const int64_t prediction = int64_t(int16_t(coefficients[2 * predictor])) * previous
            + int64_t(int16_t(coefficients[2 * predictor + 1])) * older;
        older = previous;
        previous = std::clamp<int64_t>(value * scale + ((prediction + 1024) >> 11), -32768, 32767);
        samples[index] = static_cast<int16_t>(previous);
    }
    return true;
}

inline Samples stereo(const Samples& left, const Samples& right, uint32_t rate)
{
    if (rate < 8000 || rate > 96000 || left.empty() || left.size() != right.size()
        || left.size() > rate * 2) return {};
    const size_t frames = left.size() * 48000ULL / rate;
    Samples output(frames * 2);
    for (size_t frame = 0; frame < frames; ++frame) {
        const auto position = frame * uint64_t(rate);
        const size_t index = position / 48000;
        const size_t next = std::min(index + 1, left.size() - 1);
        const int64_t fraction = position % 48000;
        const int64_t fade = std::min<size_t>({48, frame, frames - frame - 1});
        auto sample = [&](const Samples& channel) {
            const auto value = channel[index] * (48000 - fraction) + channel[next] * fraction;
            return static_cast<int16_t>(value * fade / (48000 * 48 * 2));
        };
        output[2 * frame] = sample(left);
        output[2 * frame + 1] = sample(right);
    }
    return output;
}
}
