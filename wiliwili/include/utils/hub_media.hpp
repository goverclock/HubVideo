#pragma once

#include "utils/hub_library.hpp"
#include "utils/hub_timeline.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

namespace hub {

struct AlbumProgress {
    unsigned photos=0, movies=0, internal=0, sd=0, sent=0, skipped=0, failed=0, scanErrors=0;
    std::uint64_t bytes=0;
    std::string phase="正在查找电脑", detail;
    unsigned total() const { return photos+movies; }
    unsigned done() const { return sent+skipped+failed; }
    unsigned percent() const { return total() ? (sent+skipped)*100/total() : 0; }
};
std::string syncScreenshots(const std::filesystem::path& root, std::atomic<bool>& stop,
                            std::function<void(const AlbumProgress&)> report);

class PartialCache;
enum class CacheBenchmark { Single, Pair, Relay, Hotspot };
const char* benchmarkLabel(CacheBenchmark mode);

struct SharedFile {
    std::string name;
    bool directory;
    std::uintmax_t size;
};

struct MediaSettings {
    std::string baseUrl;
    std::string apiKey;

    static std::optional<MediaSettings> load(const std::filesystem::path& file);
    bool save(const std::filesystem::path& file) const;
};

struct Download {
    enum class Route { Connecting, Direct, Hotspot, Relay, Retrying };
    enum class Lanes { Single, Opening, Pair };

    Download();
    ~Download();
    bool copyRanges(std::uintmax_t size, Ranges& ranges) const;

    std::atomic<bool> paused{false};
    std::atomic<bool> verifying{false};
    std::atomic<bool> indexing{false};
    std::atomic<std::uintmax_t> bytes{0};
    std::atomic<std::uintmax_t> tailBytes{0};
    std::atomic<std::uint64_t> received{0};
    std::atomic<std::uint64_t> networkBytes{0};
    std::atomic<long> relayStatus{0}, signalStatus{0};
    std::atomic<unsigned> retries{0};
    std::atomic<bool> playbackActive{false};
    std::atomic<Route> route{Route::Connecting};
    std::atomic<Lanes> lanes{Lanes::Single};

private:
    friend class Media;
    friend class MediaStream;
    std::unique_ptr<PartialCache> partial;
};

class MediaStream {
public:
    static std::unique_ptr<MediaStream> fromCache(const Episode& video,
        std::shared_ptr<std::atomic<bool>> cancelled, std::filesystem::path cache,
        std::shared_ptr<Download> download);
    ~MediaStream();
    std::int64_t read(char* destination, std::uint64_t length);
    std::int64_t seek(std::int64_t offset);
    std::int64_t size() const;
    void cancel();

private:
    friend class Media;
    struct State;
    std::unique_ptr<State> state;
    explicit MediaStream(std::unique_ptr<State> data);
};

class Media {
public:
    static std::optional<Media> load(const std::filesystem::path& config);
    static std::optional<Media> loadHotspot(const std::filesystem::path& config);
    static std::uint32_t networkAddress();
    static Media fromSettings(const MediaSettings& config);
    std::vector<Episode> videos() const;
    const std::string& serverUrl() const { return base; }
    bool isHotspot() const { return !localCA.empty(); }
    std::vector<ProgressEntry> watchProgress(const std::string& id = {}) const;
    void uploadProgress(const std::vector<ProgressEntry>& entries) const;
    std::vector<SharedFile> files(const std::string& path) const;
    std::vector<unsigned char> picture(const std::string& path, std::uintmax_t size,
        const std::atomic<bool>& cancel) const;
    std::string videoUrl(const Episode& video) const;
    std::string playbackOptions(int position) const;
    std::unique_ptr<MediaStream> openStream(const Episode& video, std::shared_ptr<std::atomic<bool>> cancelled,
        std::filesystem::path cache = {}, std::shared_ptr<Download> download = {}) const;
    bool cache(const Episode& video, const std::filesystem::path& target, Download& state) const;
    std::string benchmark(const Episode& video, CacheBenchmark mode, const std::filesystem::path& scratch,
        const std::atomic<bool>& cancelled) const;

private:
    std::string base;
    std::string key;
    std::string localCA;
    std::string get(const std::string& path, const std::string* data = nullptr, long timeout = 0) const;
};

std::vector<Episode> savedCatalog(const std::filesystem::path& file);
bool saveCatalog(const std::filesystem::path& file, const std::vector<Episode>& episodes);
bool remoteId(const std::string& id);
std::filesystem::path partialPath(const std::filesystem::path& target);
std::filesystem::path tailPath(const std::filesystem::path& target);
std::uintmax_t cachedBodySize(const std::filesystem::path& target, std::uintmax_t size);
std::uintmax_t cachedTailSize(const std::filesystem::path& target, std::uintmax_t size);
Ranges savedRanges(const std::filesystem::path& target, std::uintmax_t size);

}
