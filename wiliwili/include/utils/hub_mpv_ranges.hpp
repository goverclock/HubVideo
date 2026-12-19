#pragma once
#include "utils/hub_timeline.hpp"
#include <mpv/client.h>
#include <cstring>

namespace hub {
inline const mpv_node* cacheField(const mpv_node* map, const char* key) {
    if (!map || map->format != MPV_FORMAT_NODE_MAP || !map->u.list) return nullptr;
    auto* items = map->u.list;
    for (int i = 0; i < items->num; ++i)
        if (!std::strcmp(items->keys[i], key)) return &items->values[i];
    return nullptr;
}

inline double cacheTime(const mpv_node* map, const char* name) {
    const auto* value = cacheField(map, name);
    if (value && value->format == MPV_FORMAT_DOUBLE) return value->u.double_;
    if (value && value->format == MPV_FORMAT_INT64) return double(value->u.int64);
    return NAN;
}

// Property nodes belong to mpv only until the next event. Keep just the time intervals.
inline void readBufferTimes(const mpv_node* state, Ranges& out) {
    out.clear();
    const auto* ranges = cacheField(state, "seekable-ranges");
    if (ranges && ranges->format == MPV_FORMAT_NODE_ARRAY && ranges->u.list) {
        for (int i = 0; i < ranges->u.list->num; ++i) {
            auto* item = &ranges->u.list->values[i];
            double start = cacheTime(item, "start"), end = cacheTime(item, "end");
            if (std::isfinite(start) && std::isfinite(end) && end > start) out.emplace_back(start, end);
        }
    }
    if (!out.empty()) return;
    const double from = cacheTime(state, "reader-pts");
    double to = cacheTime(state, "cache-end");
    if (!std::isfinite(to)) to = from + cacheTime(state, "cache-duration");
    if (std::isfinite(from) && std::isfinite(to) && to > from) out.emplace_back(from, to);
}
}
