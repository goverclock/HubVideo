#include "utils/hub_library.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <utility>
#include <nlohmann/json.hpp>

namespace hub {
namespace fs = std::filesystem;
using nlohmann::json;

int WatchProgress::resumePosition() const {
    return finished ? 0 : std::max(0, position - 5);
}

int WatchProgress::percent() const {
    if (finished) return 100;
    if (duration <= 0) return 0;
    return static_cast<int>(std::clamp(100.0 * position / duration, 0.0, 99.0));
}

bool videoContainer(const std::string& name) {
    // Mirror HubShare VIDEO_TYPES. Only known suffixes may be used in cache paths.
    static constexpr const char* formats[] = {
        "mp4", "m4v", "mp4v", "mpv4", "f4v", "mkv", "mk3d", "webm", "mov",
        "qt", "avi", "divx", "xvid", "wmv", "asf", "flv", "mpg", "mpeg",
        "mpe", "m1v", "m2v", "vob", "mod", "vro", "m2p", "ts", "mts",
        "m2ts", "m2t", "trp", "tp", "tod", "3gp", "3gpp", "3g2", "3gpp2",
        "ogv", "ogm", "rm", "rmvb", "dv", "dif", "mxf", "h264", "264",
        "avc", "h265", "265", "hevc", "av1", "obu", "ivf", "wtv", "nut",
        "mjpeg", "mjpg",
    };
    return std::find(std::begin(formats), std::end(formats), name) != std::end(formats);
}

std::vector<Episode> localLibrary(const fs::path& directory) {
    std::vector<Episode> result;
    std::error_code error;
    const auto root = fs::canonical(directory, error);
    if (error) return result;

    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end;
         !error && it != end; it.increment(error)) {
        const auto& file = it->path();
        auto name = file.filename().u8string();
        if (name.empty() || name.front() == '.') {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code infoError;
        if (!fs::is_regular_file(it->symlink_status(infoError))) continue;

        auto extension = file.extension().u8string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (extension.empty() || !videoContainer(extension.substr(1))) continue;
        auto size = it->file_size(infoError);
        if (infoError || !size) continue;
        const auto relative = file.lexically_relative(root);
        result.push_back({relative.generic_u8string(), file.stem().u8string(),
            relative.parent_path().generic_u8string(), file.u8string(), size, relative.generic_u8string(), extension.substr(1)});
    }
    std::sort(result.begin(), result.end(), [](const Episode& a, const Episode& b) { return a.id < b.id; });
    return result;
}

History::History(fs::path file) : file(std::move(file)) {
    std::ifstream input(this->file);
    if (!input) input.open(fs::u8path(this->file.u8string() + ".previous"));
    if (!input) return;
    auto records = json::parse(input, nullptr, false);
    if (!records.is_object()) return;
    for (const auto& item : records.items()) {
        try {
            const auto& row = item.value();
            auto pos = row.at("position").get<int>();
            auto duration = row.at("duration").get<int>();
            auto seconds = row.at("updated").get<std::int64_t>();
            if (seconds < 0 || seconds > std::numeric_limits<std::int64_t>::max() / 1000) continue;
            auto updated = row.value<std::int64_t>("updated_ms", seconds * 1000);
            if (pos < 0 || duration < 0 || (duration && pos > duration) || updated < 0) continue;
            entries.emplace(item.key(), Record{{pos, duration, row.at("finished").get<bool>(), updated},
                row.value("title", std::string{}), row.value("pending_server", std::string{})});
        } catch (const json::exception&) {
            continue;
        }
    }
}

WatchProgress History::get(const std::string& id) const {
    auto record = entries.find(id);
    return record == entries.end() ? WatchProgress{} : record->second.progress;
}

bool History::update(const std::string& id, WatchProgress progress, const std::string& title,
    const std::string& server) {
    auto records = entries;
    records[id] = {progress, title, server};
    return persist(std::move(records));
}

std::vector<ProgressEntry> History::pending(const std::string& server) const {
    std::vector<ProgressEntry> result;
    for (const auto& [id, row] : entries)
        if (row.pendingServer == server && !server.empty()) result.push_back({id, row.title, row.progress});
    std::sort(result.begin(), result.end(), [](const ProgressEntry& a, const ProgressEntry& b) {
        return a.progress.updatedMs < b.progress.updatedMs;
    });
    if (result.size() > 3) result.resize(3);
    return result;
}

bool History::acknowledge(const std::string& server, const std::vector<ProgressEntry>& sent) {
    auto records = entries;
    bool changed = false;
    for (const auto& entry : sent) {
        auto it = records.find(entry.id);
        if (it != records.end() && it->second.pendingServer == server &&
            it->second.progress.updatedMs == entry.progress.updatedMs) {
            it->second.pendingServer.clear();
            changed = true;
        }
    }
    return !changed || persist(std::move(records));
}

bool History::merge(const std::vector<ProgressEntry>& remote) {
    auto records = entries;
    bool changed = false;
    for (const auto& entry : remote) {
        const auto local = records.find(entry.id);
        if (local != records.end()) {
            const auto& current = local->second.progress;
            const auto& incoming = entry.progress;
            if (current.updatedMs > incoming.updatedMs) continue;
            if (current.updatedMs == incoming.updatedMs &&
                (!local->second.pendingServer.empty() || (current.position == incoming.position &&
                    current.duration == incoming.duration && current.finished == incoming.finished))) continue;
        }
        records[entry.id] = {entry.progress, entry.title, {}};
        changed = true;
    }
    return changed && persist(std::move(records));
}

bool History::persist(Records data) {
    std::error_code error;
    fs::create_directories(file.parent_path(), error);
    if (error) return false;

    json records = json::object();
    for (const auto& [key, record] : data) {
        const auto& row = record.progress;
        records[key] = {{"position", row.position}, {"duration", row.duration},
            {"finished", row.finished}, {"updated", row.updatedMs / 1000}, {"updated_ms", row.updatedMs}};
        if (!record.pendingServer.empty()) {
            records[key]["title"] = record.title;
            records[key]["pending_server"] = record.pendingServer;
        }
    }
    const auto pending = fs::u8path(file.u8string() + ".pending");
    const auto backup = fs::u8path(file.u8string() + ".previous");
    std::ofstream output(pending, std::ios::trunc);
    output << records;
    output.close();
    if (!output) return false;

    if (fs::exists(file, error)) {
        fs::remove(backup, error);
        if (error) return false;
        fs::rename(file, backup, error);
    }
    if (error) return false;
    fs::rename(pending, file, error);
    if (error) return false;
    entries = std::move(data);
    return true;
}

}
