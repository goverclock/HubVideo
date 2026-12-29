#pragma once
#include "hub_library.hpp"
#include <algorithm>
#include <unordered_set>
#include <unordered_map>

namespace hub {
// Match by content ID, never by display name. Scan the cache once, without
// reading media data or probing the SD card for every remote episode.
template<class Partial, class ValidId, class ValidFormat>
std::vector<Episode> mergeShelf(std::vector<Episode> online, const std::vector<Episode>& known,
        const std::filesystem::path& cache, Partial hasPartial, ValidId validId, ValidFormat validFormat) {
    namespace fs = std::filesystem;
    std::unordered_set<std::string> seen, chunks;
    std::unordered_map<std::string, std::uintmax_t> files;
    for (const auto& e : online) seen.insert(e.id);
    std::error_code ec;
    fs::directory_iterator it(cache, ec), end;
    if (ec == std::errc::no_such_file_or_directory) ec.clear();
    for (; !ec && it != end; it.increment(ec)) {
        const auto& path = it->path();
        if (path.extension() == ".chunks") {
            chunks.insert(path.stem().u8string());
            continue;
        }
        if (!validId(path.stem().u8string()) || !it->is_regular_file(ec)) continue;
        std::error_code err;
        auto bytes = it->file_size(err);
        if (!err && bytes) files.emplace(path.filename().u8string(), bytes);
    }
    for (auto e : known) {
        if (!validId(e.id) || seen.count(e.id)) continue;
        const auto name = e.id + e.extension();
        auto file = files.find(name);
        const bool complete = file != files.end() && file->second == e.size;
        if (file != files.end()) files.erase(file); // Never promote a known truncated file.
        if (!complete && !(chunks.count(name) && hasPartial(e)) && !ec) continue;
        e.localOnly = true;
        seen.insert(e.id);
        online.push_back(std::move(e));
    }
    for (const auto& pair : files) {
        auto path = fs::u8path(pair.first);
        auto id = path.stem().u8string(), ext = path.extension().u8string();
        if (ext.empty() || !validFormat(ext.substr(1)) || !seen.insert(id).second) continue;
        auto title = id.substr(0, 12) + ext;
        online.push_back({id, title, "未识别缓存", "", pair.second, "未识别缓存/" + title, ext.substr(1), true});
    }
    std::stable_sort(online.begin(), online.end(), [](const Episode& a, const Episode& b) {
        return a.relativePath < b.relativePath;
    });
    return online;
}
}
