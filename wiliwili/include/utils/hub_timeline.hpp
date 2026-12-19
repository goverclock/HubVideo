#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace hub {
using Ranges = std::vector<std::pair<double, double>>;

// SD snapshots are byte-based estimates. Never fill the holes between parallel requests.
inline Ranges blockRanges(const std::vector<unsigned char>& bits, std::uintmax_t block,
                          std::uintmax_t body, std::uintmax_t total, bool tail) {
    Ranges result;
    if (!total || !block || body > total) return result;
    for (std::size_t i = 0; i < bits.size();) {
        if (!bits[i]) { ++i; continue; }
        const auto first = i;
        while (i < bits.size() && bits[i]) ++i;
        if (first * block < body)
            result.emplace_back(double(first * block) / total, double(std::min(i * block, body)) / total);
    }
    if (tail && body < total) result.emplace_back(double(body) / total, 1.0);
    return result;
}

struct CacheTimeline {
    Ranges disk, visible;
    bool complete = false;

    void update(const Ranges& seconds, double duration) {
        if (complete) { visible = {{0, 1}}; return; }
        visible = disk;
        if (duration > 0 && std::isfinite(duration)) {
            for (auto [a, b] : seconds) {
                if (!std::isfinite(a) || !std::isfinite(b) || b <= a || b <= 0 || a >= duration) continue;
                visible.emplace_back(std::max(0.0, a / duration), std::min(1.0, b / duration));
            }
        }
        std::sort(visible.begin(), visible.end());
        std::size_t used = 0;
        for (const auto range : visible) {
            if (used && range.first <= visible[used - 1].second)
                visible[used - 1].second = std::max(visible[used - 1].second, range.second);
            else visible[used++] = range;
        }
        visible.resize(used);
    }
    bool contains(double point) const {
        return std::any_of(visible.begin(), visible.end(), [point](const auto& r) {
            return point >= r.first && (point < r.second || (point == 1 && r.second == 1));
        });
    }
};
}
