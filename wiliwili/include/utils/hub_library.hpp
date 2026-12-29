#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace hub {

bool videoContainer(const std::string& name);

struct Episode {
    std::string id;
    std::string title;
    std::string folder;
    std::string source;
    std::uintmax_t size;
    std::string relativePath;
    std::string container = "mp4";
    bool localOnly = false;
    std::string extension() const { return "." + container; }
};

struct WatchProgress {
    int position = 0;
    int duration = 0;
    bool finished = false;
    std::int64_t updatedMs = 0;

    int resumePosition() const;
    int percent() const;
};

struct ProgressEntry {
    std::string id;
    std::string title;
    WatchProgress progress;
};

std::vector<Episode> localLibrary(const std::filesystem::path& directory);

class History {
public:
    explicit History(std::filesystem::path file);
    WatchProgress get(const std::string& id) const;
    bool update(const std::string& id, WatchProgress progress, const std::string& title = {},
        const std::string& server = {});
    std::vector<ProgressEntry> pending(const std::string& server) const;
    bool acknowledge(const std::string& server, const std::vector<ProgressEntry>& sent);
    bool merge(const std::vector<ProgressEntry>& remote);

private:
    struct Record {
        WatchProgress progress;
        std::string title;
        std::string pendingServer;
    };
    using Records = std::unordered_map<std::string, Record>;
    bool persist(Records records);
    std::filesystem::path file;
    Records entries;
};

}
