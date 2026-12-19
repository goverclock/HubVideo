#pragma once
#include "hub_library.hpp"
#include <chrono>

namespace hub {
inline std::string singleEpisodeFolder(const std::vector<Episode>& videos) {
    if (videos.empty()) return {};
    const auto& folder = videos.front().folder;
    for (const auto& video : videos)
        if (video.folder != folder) return {};
    return folder;
}

struct CacheSleepPolicy {
    using Clock = std::chrono::steady_clock;
    Clock::time_point lastProgress = Clock::now();
    std::uint64_t network = 0, written = 0;

    bool keepAwake(Clock::time_point now, std::uint64_t bytes, std::uint64_t saved, bool verifying) {
        if (bytes > network || saved > written) lastProgress = now;
        network = bytes;
        written = saved;
        return verifying || now - lastProgress < std::chrono::minutes(5);
    }
};
}
