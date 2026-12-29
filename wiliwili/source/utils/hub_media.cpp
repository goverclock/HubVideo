#include "utils/hub_media.hpp"
#include "utils/hub_pictures.hpp"
#include "utils/hub_peer.hpp"
#include "utils/hub_direct_cache.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <string_view>
#include <thread>
#include <utility>

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#ifdef __SWITCH__
#include <switch.h>
#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>
#include <map>
#endif

namespace hub {
namespace fs = std::filesystem;

struct RangeResponse {
    std::string expected;
    bool matched = false;
};

namespace {
using nlohmann::json;
using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using Headers = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;
using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;
using Multi = std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)>;
constexpr std::uintmax_t downloadRangeSize = 4 * 1024 * 1024;
constexpr std::uintmax_t downloadTailSize = 3 * 1024 * 1024;
constexpr std::uintmax_t largeVideoSize = 128 * 1024 * 1024;
}

namespace {
std::uintmax_t bodySize(std::uintmax_t total) {
    return total >= largeVideoSize ? total - downloadTailSize : total;
}
}

Download::Download() : partial(std::make_unique<PartialCache>()) {}
Download::~Download() = default;

bool Download::copyRanges(std::uintmax_t size, Ranges& ranges) const {
    std::vector<unsigned char> bits;
    if (!partial->trySnapshot(bits)) return false;
    ranges = blockRanges(bits, PartialCache::block, bodySize(size), size, tailBytes.load() != 0);
    return true;
}

Ranges savedRanges(const fs::path& target, std::uintmax_t size) {
    auto bits = PartialCache::savedBlocks(partialPath(target), bodySize(size));
    return blockRanges(bits, PartialCache::block, bodySize(size), size, cachedTailSize(target, size) != 0);
}

namespace {
struct ClosePartial {
    PartialCache& partial;
    ~ClosePartial() { partial.close(); }
};

class RelayPlan {
public:
    bool parallel() const { return phase == ProbePair || phase == KeepPair; }

    void update(std::uintmax_t offset, bool playing) {
        using namespace std::chrono;
        const auto now = steady_clock::now();
        if (playing) {
            phase = ProbeSingle;
        } else {
            const auto elapsed = duration<double>(now - started).count();
            const auto window = phase == KeepPair ? 120 : phase == KeepSingle ? 45 : 20;
            if (elapsed < window) return;
            const auto rate = (offset - startOffset) / elapsed;
            if (phase == ProbeSingle) {
                baseline = rate;
                phase = rate > 0 ? ProbePair : KeepSingle;
            } else if (phase == ProbePair) {
                phase = rate >= baseline * 1.08 ? KeepPair : KeepSingle;
            } else {
                phase = ProbeSingle;
            }
        }
        started = now;
        startOffset = offset;
    }

    explicit RelayPlan(std::uintmax_t offset) : startOffset(offset) {}

private:
    enum { ProbeSingle, ProbePair, KeepSingle, KeepPair } phase = ProbeSingle;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    std::uintmax_t startOffset;
    double baseline = 0;
};

Curl request(const std::string& url, const Headers& headers, const std::string& localCA = {}) {
    Curl handle(curl_easy_init(), curl_easy_cleanup);
    if (!handle) throw std::runtime_error("无法启动网络请求");
    curl_easy_setopt(handle.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(handle.get(), CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(handle.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(handle.get(), CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(handle.get(), CURLOPT_NOSIGNAL, 1L);
#ifdef __SWITCH__
    curl_easy_setopt(handle.get(), CURLOPT_CAINFO, "romfs:/hub/ca.pem");
#endif
    if (!localCA.empty()) {
        curl_easy_setopt(handle.get(), CURLOPT_CAINFO, localCA.c_str());
        curl_easy_setopt(handle.get(), CURLOPT_NOPROXY, "*");
        curl_easy_setopt(handle.get(), CURLOPT_CONNECTTIMEOUT_MS, 1300L);
    }
    return handle;
}

std::string checkedPath(const std::string& value) {
    if (value.empty() || value.size() > 4096 || value.find_first_of("\\:") != std::string::npos
        || value.find('\0') != std::string::npos)
        throw std::runtime_error("片库路径无效");
    std::size_t at = 0;
    while (at <= value.size()) {
        auto end = value.find('/', at);
        auto component = value.substr(at, end == std::string::npos ? end : end - at);
        if (component.empty() || component == "." || component == "..")
            throw std::runtime_error("片库路径无效");
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return value;
}

std::vector<Episode> parseVideos(const json& list, bool fromDisk = false) {
    if (!list.is_array()) throw std::runtime_error("片库资料格式无效");
    std::vector<Episode> result;
    for (const auto& row : list) {
        auto id = row.at("id").get<std::string>();
        auto path = row.at("title").get<std::string>();
        for (std::size_t separator = path.find(" / "); separator != std::string::npos;
             separator = path.find(" / ", separator + 1)) {
            path.replace(separator, 3, "/");
        }
        checkedPath(path);
        if (!remoteId(id) || !row.at("size").is_number_unsigned()) continue;
        auto size = row.at("size").get<std::uintmax_t>();
        if (!size) continue;
        auto name = fs::u8path(path);
        auto container = row.value("container", std::string{"mp4"});
        if (!videoContainer(container)) continue;
        result.push_back({std::move(id), name.filename().u8string(), name.parent_path().generic_u8string(),
            "", size, std::move(path), std::move(container), fromDisk && row.value("localOnly", false)});
    }
    std::sort(result.begin(), result.end(), [](const Episode& a, const Episode& b) {
        return a.relativePath < b.relativePath;
    });
    return result;
}

std::size_t collect(char* data, std::size_t size, std::size_t count, void* opaque) {
    auto& body = *static_cast<std::string*>(opaque);
    const auto length = size * count;
    if (length > 8 * 1024 * 1024 - body.size()) return 0;
    body.append(data, length);
    return length;
}

MediaPeer::Signal mediaSignaling(const std::string& base, const std::string& key, const std::string& id,
    std::atomic<long>* status = nullptr) {
    return [base, key, id, status](const std::string& offer, const MediaPeer::Stop& stop) {
        const std::string auth = "Authorization: Bearer " + key;
        Headers headers(curl_slist_append(nullptr, auth.c_str()), curl_slist_free_all);
        if (!headers) return MediaPeer::Answer{};
        auto* extended = curl_slist_append(headers.get(), "Content-Type: application/json");
        if (!extended) return MediaPeer::Answer{};
        if (extended != headers.get()) {
            headers.release();
            headers.reset(extended);
        }
        auto handle = request(base + "connect", headers);
        const auto message = json{{"id", id}, {"sdp", offer}}.dump();
        if (message.size() > 32768) return MediaPeer::Answer{};
        std::string response;
        curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, message.c_str());
        curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(message.size()));
        curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT, 18L);
        curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, collect);
        curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(handle.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(handle.get(), CURLOPT_XFERINFOFUNCTION,
            +[](void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
                return (*static_cast<const MediaPeer::Stop*>(context))() ? 1 : 0;
            });
        curl_easy_setopt(handle.get(), CURLOPT_XFERINFODATA, &stop);
        const auto result = curl_easy_perform(handle.get());
        if (status) {
            long code = 0;
            curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &code);
            *status = code;
        }
        if (result != CURLE_OK || response.size() > 65536) return MediaPeer::Answer{};
        const auto answer = json::parse(response, nullptr, false);
        if (!answer.is_object() || !answer.contains("sdp") || !answer["sdp"].is_string())
            return MediaPeer::Answer{};
        auto sdp = answer["sdp"].get<std::string>();
        if (sdp.compare(0, 3, "v=0")) return MediaPeer::Answer{};
        constexpr auto oldDefault = 4 * 1024 * 1024;
        const auto cap = answer.contains("max_range") && answer["max_range"].is_number_unsigned()
            ? answer["max_range"].get<std::uintmax_t>() : oldDefault;
        return MediaPeer::Answer{std::move(sdp), cap};
    };
}

enum class Verification { Match, Mismatch, Incomplete };

Verification verify(const fs::path& target, const std::string& expected, const std::atomic<bool>& paused) {
#ifdef __SWITCH__
    std::ifstream input(target, std::ios::binary);
    if (!input) return Verification::Incomplete;
    Sha256Context hash;
    sha256ContextCreate(&hash);
    std::vector<char> buffer(128 * 1024);
    while (input.read(buffer.data(), buffer.size()) || input.gcount()) {
        if (paused) return Verification::Incomplete;
        sha256ContextUpdate(&hash, buffer.data(), input.gcount());
    }
    if (!input.eof() || input.bad() || paused) return Verification::Incomplete;
    unsigned char digest[32];
    sha256ContextGetHash(&hash, digest);
    std::string hex;
    const std::string digits = "0123456789abcdef";
    for (const auto byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex == expected ? Verification::Match : Verification::Mismatch;
#else
    (void)target;
    (void)expected;
    (void)paused;
    return Verification::Incomplete;
#endif
}

std::size_t readRangeHeader(char* data, std::size_t width, std::size_t count, void* opaque) {
    auto& response = *static_cast<RangeResponse*>(opaque);
    const auto length = width * count;
    std::string_view line(data, length);
    constexpr std::string_view field = "content-range:";
    if (line.substr(0, 5) == "HTTP/") response.matched = false;
    if (line.size() >= field.size() && std::equal(field.begin(), field.end(), line.begin(),
        [](char a, unsigned char b) { return a == std::tolower(b); })) {
        line.remove_prefix(field.size());
        const auto first = line.find_first_not_of(" \t");
        const auto last = line.find_last_not_of(" \t\r\n");
        response.matched = first != std::string_view::npos && last != std::string_view::npos &&
            line.substr(first, last - first + 1) == response.expected;
    }
    return length;
}

// Validate recovery with useful bytes outside both HTTP ranges. No network waits
// on curl's progress callback and no duplicate probe traffic.
struct DirectCheck {
    MediaPeer& peer;
    Download& state;
    PartialCache& file;
    std::uintmax_t offset, end;
    std::atomic<bool> cancel{false};
    std::future<bool> pending;

    ~DirectCheck() {
        cancel = true;
        if (pending.valid()) pending.wait();
    }

    bool poll() {
        using namespace std::chrono;
        if (pending.valid()) {
            if (pending.wait_for(milliseconds(0)) != std::future_status::ready) return false;
            return pending.get();
        }
        if (offset >= end || end - offset <= 65536 || file.hasFragment(offset)) return false;
        if (peer.probe([s = &state] { return s->paused.load(); }) < PartialCache::block) return false;
        pending = std::async(std::launch::async, [this] {
            std::vector<char> data;
            data.reserve(65536);
            const auto started = steady_clock::now();
            const auto ok = peer.fetch(offset, 65536, [&](const char* bytes, std::size_t n) {
                if (n > 65536 - data.size()) return false;
                data.insert(data.end(), bytes, bytes + n);
                state.networkBytes += n;
                return true;
            }, [&] { return cancel || state.paused || steady_clock::now() - started >= seconds(6); });
            const bool valid = ok && data.size() == 65536;
            file.keepFragment(offset, std::move(data));
            return valid;
        });
        return false;
    }
};

struct Transfer {
    CURL* curl;
    Download& state;
    std::uintmax_t position;
    std::uintmax_t end;
    char* buffer;
    const std::atomic<bool>* stop;
    RangeResponse response;
    PartialCache* output = nullptr;
    DirectCheck* reconnect = nullptr;
    std::uintmax_t committed = position;
    std::chrono::steady_clock::time_point lastData = std::chrono::steady_clock::now(), nextProbe{};
    bool writeError = false, directReady = false;

    bool interrupted() const {
        return state.paused || (stop && (*stop || state.playbackActive));
    }

    bool poll() {
        using namespace std::chrono;
        if (interrupted()) return true;
        const auto now = steady_clock::now();
        if (reconnect && !directReady && now >= nextProbe) {
            nextProbe = now + milliseconds(500);
            directReady = reconnect->poll();
        }
        return now - lastData >= seconds(12) ||
            directReady;
    }
};

std::size_t recordMedia(Transfer& transfer, const char* data, std::size_t length) {
    if (transfer.interrupted() || length > transfer.end - transfer.position) return 0;
    std::memcpy(transfer.buffer, data, length);
    transfer.buffer += length;
    transfer.position += length;
    transfer.lastData = std::chrono::steady_clock::now();
    transfer.state.networkBytes += length;
    while (transfer.output && transfer.committed < transfer.end) {
        const auto n = std::min(PartialCache::block, transfer.end - transfer.committed);
        const auto used = transfer.position - transfer.committed;
        if (used < n) break;
        if (!transfer.output->put(transfer.committed, transfer.buffer - used, n)) {
            transfer.writeError = true;
            return 0;
        }
        transfer.committed += n;
        transfer.state.bytes += n;
        transfer.state.received += n;
    }
    return length;
}

std::size_t writeMedia(char* data, std::size_t size, std::size_t count, void* opaque) {
    auto& transfer = *static_cast<Transfer*>(opaque);
    long code = 0;
    curl_easy_getinfo(transfer.curl, CURLINFO_RESPONSE_CODE, &code);
    if (code != 206 || !transfer.response.matched) return 0;
    try { return recordMedia(transfer, data, size * count); }
    catch (...) { transfer.writeError = true; return 0; }
}

bool fetchHttpRange(Transfer& transfer, std::uintmax_t total) {
    const auto range = std::to_string(transfer.position) + "-" + std::to_string(transfer.end - 1);
    transfer.response = {"bytes " + range + "/" + std::to_string(total)};
    auto* handle = transfer.curl;
    transfer.lastData = std::chrono::steady_clock::now();
    curl_easy_setopt(handle, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, writeMedia);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(handle, CURLOPT_HEADERFUNCTION, readRangeHeader);
    curl_easy_setopt(handle, CURLOPT_HEADERDATA, &transfer.response);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, 25L);
    curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION,
        +[](void* ctx, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            try { return static_cast<Transfer*>(ctx)->poll() ? 1 : 0; }
            catch (...) { return 1; }
        });
    curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &transfer);
    const auto result = curl_easy_perform(handle);
    long status = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
    if (!transfer.stop)
        transfer.state.relayStatus = status == 0 || (status == 206 && result != CURLE_OK)
            ? -static_cast<long>(result) : status;
    return !transfer.writeError && (status == 0 || status >= 500 || (status == 206 && transfer.response.matched));
}

bool fetchBody(Transfer& transfer, std::uintmax_t total, PartialCache& file) {
    transfer.output = &file;
    const auto prefix = file.takeFragment(transfer.position);
    if (!prefix.empty()) {
        std::memcpy(transfer.buffer, prefix.data(), prefix.size());
        transfer.buffer += prefix.size();
        transfer.position += prefix.size();
    }
    const bool ok = fetchHttpRange(transfer, total);
    const auto used = transfer.position - transfer.committed;
    if (used && !transfer.writeError)
        file.keepFragment(transfer.committed, std::vector<char>(transfer.buffer - used, transfer.buffer));
    return ok;
}

bool fetchPeerRange(Transfer& transfer, MediaPeer& peer) {
    return peer.fetch(transfer.position, transfer.end - transfer.position,
        [&transfer](const char* data, std::size_t length) { return recordMedia(transfer, data, length) == length; },
        [&transfer] { return transfer.interrupted(); });
}

bool fetchMediaRange(Transfer& transfer, std::uintmax_t total, MediaPeer& peer, bool direct) {
    if (direct) {
        transfer.state.route = Download::Route::Direct;
        if (fetchPeerRange(transfer, peer)) return true;
    }
    if (transfer.interrupted()) return true;
    if (transfer.state.route != Download::Route::Hotspot) transfer.state.route = Download::Route::Relay;
    transfer.end = transfer.position + std::min(downloadRangeSize, transfer.end - transfer.position);
    return transfer.end == transfer.position || fetchHttpRange(transfer, total);
}

void fetchTail(CURL* handle, Download& state, const fs::path& target, std::uintmax_t total, MediaPeer& peer) {
    const auto start = total - downloadTailSize;
    const auto tail = tailPath(target);
    const auto pending = fs::u8path(tail.u8string() + ".pending");
    File file(std::fopen(pending.u8string().c_str(), "wb"), std::fclose);
    if (!file) return;
    std::error_code error;
    std::vector<char> bytes(downloadTailSize);
    Transfer transfer{handle, state, start, total, bytes.data(), nullptr, {}};
    state.indexing = true;
    const auto canDirect = state.route != Download::Route::Hotspot && peer.connect([&state] { return state.paused.load(); }) >= downloadTailSize;
    const auto complete = fetchMediaRange(transfer, total, peer, canDirect) && transfer.position == total &&
        std::fwrite(bytes.data(), 1, bytes.size(), file.get()) == bytes.size();
    const auto flushed = std::fclose(file.release()) == 0;
    if (complete && flushed) {
        fs::remove(tail, error);
        if (!error) fs::rename(pending, tail, error);
    }
    fs::remove(pending, error);
    if (complete && flushed && !error) state.received += downloadTailSize;
    state.indexing = false;
}
}

struct MediaStream::State {
    State(std::uint64_t length, std::shared_ptr<std::atomic<bool>> cancelled, fs::path cache,
          std::shared_ptr<Download> download)
        : length(length), cancelled(std::move(cancelled)), cache(std::move(cache)), download(std::move(download)),
          headers(nullptr, curl_slist_free_all), easy(nullptr, curl_easy_cleanup), multi(nullptr, curl_multi_cleanup),
          peer({}, {}), hotspot(false) {
        if (this->download) this->download->playbackActive = true;
    }

    State(const std::string& url, const std::string& key, std::uint64_t length,
        std::shared_ptr<std::atomic<bool>> cancelled, fs::path cache, std::shared_ptr<Download> download,
        const std::string& id, const std::string& localCA, MediaPeer::Signal signaling)
        : length(length), cancelled(std::move(cancelled)), cache(std::move(cache)), download(std::move(download)),
          ring(1024 * 1024),
          headers(curl_slist_append(nullptr, ("Authorization: Bearer " + key).c_str()), curl_slist_free_all),
          easy(request(url, headers, localCA)), multi(curl_multi_init(), curl_multi_cleanup), peer(id, std::move(signaling)), hotspot(!localCA.empty()) {
        if (!headers || !multi) throw std::runtime_error("Unable to open media stream");
        curl_easy_setopt(easy.get(), CURLOPT_HEADERFUNCTION, readRangeHeader);
        curl_easy_setopt(easy.get(), CURLOPT_HEADERDATA, &response);
        curl_easy_setopt(easy.get(), CURLOPT_WRITEFUNCTION, receive);
        curl_easy_setopt(easy.get(), CURLOPT_WRITEDATA, this);
        curl_easy_setopt(easy.get(), CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(easy.get(), CURLOPT_LOW_SPEED_TIME, 15L);
        if (this->download) this->download->playbackActive = true;
    }

    ~State() {
        detach();
        if (download) download->playbackActive = false;
    }

    void detach() {
        if (attached) curl_multi_remove_handle(multi.get(), easy.get());
        attached = false;
    }

    bool attach() {
        end = position + std::min<std::uint64_t>(downloadRangeSize, length - position);
        range = std::to_string(position) + "-" + std::to_string(end - 1);
        response = {"bytes " + range + "/" + std::to_string(length)};
        paused = false;
        received = position;
        curl_easy_setopt(easy.get(), CURLOPT_RANGE, range.c_str());
        attached = curl_multi_add_handle(multi.get(), easy.get()) == CURLM_OK;
        return attached;
    }

    static std::size_t receive(char* data, std::size_t width, std::size_t count, void* opaque) {
        auto& stream = *static_cast<State*>(opaque);
        const auto length = width * count;
        long status = 0;
        curl_easy_getinfo(stream.easy.get(), CURLINFO_RESPONSE_CODE, &status);
        if (*stream.cancelled || status != 206 || !stream.response.matched || length > stream.end - stream.received)
            return 0;
        if (length > stream.ring.size() - stream.available) {
            stream.paused = true;
            return CURL_WRITEFUNC_PAUSE;
        }
        const auto tail = (stream.head + stream.available) % stream.ring.size();
        const auto first = std::min(length, stream.ring.size() - tail);
        std::memcpy(stream.ring.data() + tail, data, first);
        if (first < length) std::memcpy(stream.ring.data(), data + first, length - first);
        stream.available += length;
        stream.received += length;
        return length;
    }

    void discard(std::size_t amount) {
        head = (head + amount) % ring.size();
        available -= amount;
        position += amount;
    }

    std::size_t readCache(char* destination, std::uint64_t requested) {
        if (cache.empty()) return 0;
        auto readFile = [&](const fs::path& path, std::uint64_t start) -> std::size_t {
            std::error_code error;
            const auto size = fs::file_size(path, error);
            if (error || size > length - start || position < start || position - start >= size) return 0;
            const auto offset = position - start;
            std::ifstream file(path, std::ios::binary);
            file.seekg(offset);
            const auto amount = std::min({requested, size - offset, std::uint64_t{1024 * 1024}});
            file.read(destination, amount);
            return static_cast<std::size_t>(file.gcount());
        };
        // Reuse the downloader's handle while the partial file is open for writing.
        const auto shared = download ? download->partial->read(position, destination, requested) : std::nullopt;
        if (shared && *shared) return *shared;
        if (!shared) {
            if (!openedPartial) {
                openedPartial = true;
                offline.open(partialPath(cache), bodySize(length), true);
            }
            const auto local = offline.read(position, destination, requested);
            if (local && *local) return *local;
        }
        if (length >= largeVideoSize && position >= length - downloadTailSize && cachedTailSize(cache, length)) {
            if (const auto size = readFile(tailPath(cache), length - downloadTailSize)) return size;
        }
        return readFile(cache, 0);
    }

    bool pump() {
        if (!hotspot && !attached && pumpPeer()) return true;
        if (!attached && !attach()) return false;
        if (paused) {
            paused = false;
            if (curl_easy_pause(easy.get(), CURLPAUSE_CONT) != CURLE_OK) return false;
        }
        while (!*cancelled) {
            int running = 0;
            if (curl_multi_perform(multi.get(), &running) != CURLM_OK) return false;
            if (!running) {
                int remaining = 0;
                while (curl_multi_info_read(multi.get(), &remaining)) {}
                detach();
                return available != 0;
            }
            if (available) return true;
            if (curl_multi_poll(multi.get(), nullptr, 0, 125, nullptr) != CURLM_OK) return false;
        }
        return false;
    }

    bool pumpPeer() {
        const auto stopped = [this] { return cancelled->load(); };
        const auto count = std::min<std::uintmax_t>({peer.probe(stopped), length - position, 512 * 1024});
        if (!count) return false;
        head = 0;
        peer.fetch(position, count, [this](const char* data, std::size_t size) {
            std::memcpy(ring.data() + available, data, size);
            available += size;
            return true;
        }, stopped);
        return available != 0;
    }

    std::uint64_t length;
    std::shared_ptr<std::atomic<bool>> cancelled;
    fs::path cache;
    std::shared_ptr<Download> download;
    PartialCache offline;
    bool openedPartial = false;
    std::vector<char> ring;
    Headers headers;
    Curl easy;
    Multi multi;
    MediaPeer peer;
    std::string range;
    RangeResponse response;
    std::uint64_t position = 0;
    std::uint64_t received = 0;
    std::uint64_t end = 0;
    std::size_t head = 0;
    std::size_t available = 0;
    bool attached = false;
    bool paused = false;
    const bool hotspot;
};

MediaStream::MediaStream(std::unique_ptr<State> data) : state(std::move(data)) {}
MediaStream::~MediaStream() = default;

std::unique_ptr<MediaStream> MediaStream::fromCache(const Episode& video,
    std::shared_ptr<std::atomic<bool>> cancelled, fs::path cache, std::shared_ptr<Download> download) {
    if (!cancelled || cache.empty() || !video.size || video.size > std::numeric_limits<std::int64_t>::max())
        throw std::runtime_error("Invalid offline stream");
    auto state = std::make_unique<State>(video.size, std::move(cancelled), std::move(cache), std::move(download));
    return std::unique_ptr<MediaStream>(new MediaStream(std::move(state)));
}

std::int64_t MediaStream::read(char* destination, std::uint64_t length) {
    if (*state->cancelled) return -1;
    if (state->position == state->length || length == 0) return 0;
    if (const auto cached = state->readCache(destination, length)) {
        state->detach();
        state->head = state->available = 0;
        state->position += cached;
        return cached;
    }
    // Offline gaps are EOF for this read. Keep the original size so the demuxer can seek to the tail.
    if (!state->easy) return 0;
    if (!state->available) {
        if (!state->pump()) {
            state->detach();
            if (*state->cancelled || !state->pump()) return -1;
        }
    }
    if (*state->cancelled) return -1;
    const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(length, state->available));
    const auto first = std::min(amount, state->ring.size() - state->head);
    std::memcpy(destination, state->ring.data() + state->head, first);
    if (first < amount) std::memcpy(destination + first, state->ring.data(), amount - first);
    state->discard(amount);
    return static_cast<std::int64_t>(amount);
}

std::int64_t MediaStream::seek(std::int64_t offset) {
    if (*state->cancelled || offset < 0 || static_cast<std::uint64_t>(offset) > state->length) return -1;
    auto position = static_cast<std::uint64_t>(offset);
    if (state->easy && position >= state->position && position - state->position <= state->available) {
        state->discard(static_cast<std::size_t>(position - state->position));
    } else {
        state->detach();
        state->head = state->available = 0;
        state->position = position;
    }
    return offset;
}

std::int64_t MediaStream::size() const { return static_cast<std::int64_t>(state->length); }

void MediaStream::cancel() { *state->cancelled = true; }

std::unique_ptr<MediaStream> Media::openStream(const Episode& video, std::shared_ptr<std::atomic<bool>> cancelled,
    fs::path cache, std::shared_ptr<Download> download) const {
    if (!cancelled || !video.size || video.size > std::numeric_limits<std::int64_t>::max())
        throw std::runtime_error("Invalid media stream");
    auto stream = std::make_unique<MediaStream::State>(videoUrl(video), key, video.size, std::move(cancelled),
        std::move(cache), std::move(download), video.id, localCA, mediaSignaling(base, key, video.id));
    return std::unique_ptr<MediaStream>(new MediaStream(std::move(stream)));
}

bool remoteId(const std::string& id) {
    return id.size() == 64 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::optional<MediaSettings> MediaSettings::load(const fs::path& file) {
    std::ifstream input(file);
    if (!input) input.open(fs::u8path(file.u8string() + ".previous"));
    if (!input) return std::nullopt;
    auto doc = json::parse(input);
    return MediaSettings{doc.at("base_url").get<std::string>(), doc.at("api_key").get<std::string>()};
}

bool MediaSettings::save(const fs::path& file) const {
    std::error_code error;
    fs::create_directories(file.parent_path(), error);
    if (error) return false;
    const auto pending = fs::u8path(file.u8string() + ".pending");
    const auto backup = fs::u8path(file.u8string() + ".previous");
    std::ofstream output(pending, std::ios::trunc);
    output << json{{"base_url", baseUrl}, {"api_key", apiKey}};
    output.close();
    if (!output) {
        fs::remove(pending, error);
        return false;
    }
    if (fs::exists(file, error)) {
        fs::remove(backup, error);
        if (!error) fs::rename(file, backup, error);
    }
    if (!error) fs::rename(pending, file, error);
    if (error) {
        std::error_code restore;
        if (!fs::exists(file, restore) && !restore) fs::rename(backup, file, restore);
        fs::remove(pending, restore);
        return false;
    }
    fs::remove(backup, error);
    return true;
}

std::optional<Media> Media::load(const fs::path& config) {
    const auto settings = MediaSettings::load(config);
    if (!settings) return std::nullopt;
    return fromSettings(*settings);
}

std::uint32_t Media::networkAddress() {
#ifdef __SWITCH__
    std::uint32_t address = 0;
    if (R_SUCCEEDED(nifmGetCurrentIpAddress(&address))) return address;
#endif
    return 0;
}

#ifdef __SWITCH__
namespace {
std::string screenshotHost() {
    u32 ip=0, mask=0, gw=0, dns=0, dns2=0;
    if (R_FAILED(nifmGetCurrentIpConfigInfo(&ip,&mask,&gw,&dns,&dns2)) || !ip || !mask) return {};
    if ((ip & mask)==(inet_addr("192.168.137.1") & mask) && gw==inet_addr("192.168.137.1"))
        return "192.168.137.1";
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    if (fd<0) return {};
    struct Close { int fd; ~Close(){ close(fd); } } guard{fd};
    int yes=1;
    if (setsockopt(fd,SOL_SOCKET,SO_BROADCAST,&yes,sizeof(yes))<0) return {};
    sockaddr_in target{};
    target.sin_family=AF_INET;
    target.sin_port=htons(17833);
    target.sin_addr.s_addr=ip | ~mask;
    constexpr char query[]="HubVideo/album/1?";
    constexpr char answer[]="HubVideo/album/1!";
    for (int i=0;i<2;++i) {
        sendto(fd,query,sizeof(query)-1,0,reinterpret_cast<sockaddr*>(&target),sizeof(target));
        pollfd p{fd,POLLIN,0};
        if (poll(&p,1,600)<=0 || !(p.revents&POLLIN)) continue;
        sockaddr_in peer{};
        socklen_t len=sizeof(peer);
        char response[64], host[INET_ADDRSTRLEN];
        auto n=recvfrom(fd,response,sizeof(response),0,reinterpret_cast<sockaddr*>(&peer),&len);
        if (n==sizeof(answer)-1 && !memcmp(response,answer,n) && peer.sin_port==target.sin_port &&
            (peer.sin_addr.s_addr & mask)==(ip & mask) && inet_ntop(AF_INET,&peer.sin_addr,host,sizeof(host)))
            return host;
    }
    return {};
}

std::string albumTitle(u64 id) {
    auto data=std::make_unique<NsApplicationControlData>();
    u64 size=0;
    NacpLanguageEntry* entry=nullptr;
    if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage,id,data.get(),sizeof(*data),&size))
        && size>=sizeof(data->nacp) && R_SUCCEEDED(nacpGetLanguageEntry(&data->nacp,&entry)) && entry)
        return std::string(entry->name,strnlen(entry->name,sizeof(entry->name)));
    return {};
}
}

std::string syncScreenshots(const fs::path& root, std::atomic<bool>& stop,
                            std::function<void(const AlbumProgress&)> report) {
    AlbumProgress progress;
    // Discovery contains no credentials. The TLS identity stays fixed at the paired certificate's SAN.
    auto ca=(root/"hotspot-ca.pem").u8string();
    std::ifstream pairing(root/"hotspot.json");
    if (!pairing || !fs::is_regular_file(ca)) return "相册同步 · 未配对电脑";
    auto host=screenshotHost();
    if (host.empty() || stop) return "相册同步 · 等待局域网电脑";
    progress.phase="正在核对电脑备份";
    report(progress);
    auto key=json::parse(pairing).at("api_key").get<std::string>();
    Media::fromSettings({"https://192.168.137.1:17833/",key});
    Headers headers(curl_slist_append(nullptr,("Authorization: Bearer "+key).c_str()),curl_slist_free_all);
    Headers mapping(curl_slist_append(nullptr,("192.168.137.1:17833:"+host+":17833").c_str()),curl_slist_free_all);
    if (!headers || !mapping || !curl_slist_append(headers.get(),"Content-Type: application/octet-stream") ||
        !curl_slist_append(headers.get(),"Expect:")) throw std::bad_alloc();
    auto handle=request("https://192.168.137.1:17833/shots",headers,ca);
    if (curl_easy_setopt(handle.get(),CURLOPT_CONNECT_TO,mapping.get())!=CURLE_OK) return "相册同步 · 无法连接电脑";
    curl_easy_setopt(handle.get(),CURLOPT_TIMEOUT,15L);
    curl_easy_setopt(handle.get(),CURLOPT_NOPROGRESS,0L);
    curl_easy_setopt(handle.get(),CURLOPT_XFERINFODATA,&stop);
    curl_easy_setopt(handle.get(),CURLOPT_XFERINFOFUNCTION,
        +[](void* ptr,curl_off_t,curl_off_t,curl_off_t,curl_off_t)->int {
            return static_cast<std::atomic<bool>*>(ptr)->load()?1:0;
        });
    std::string body;
    curl_easy_setopt(handle.get(),CURLOPT_WRITEFUNCTION,collect);
    curl_easy_setopt(handle.get(),CURLOPT_WRITEDATA,&body);
    auto perform=[&] {
        body.clear();
        if (stop || curl_easy_perform(handle.get())!=CURLE_OK) return false;
        long code=0;
        curl_easy_getinfo(handle.get(),CURLINFO_RESPONSE_CODE,&code);
        return code==200;
    };
    if (!perform()) return "相册同步 · 电脑连接或配对失败";
    const auto existing=json::parse(body).at("files").get<std::map<std::string,u64>>();
    if (R_FAILED(capsaInitialize())) return "相册同步 · 无法访问系统相册";
    struct Sessions {
        bool names=R_SUCCEEDED(nsInitialize());
        ~Sessions(){ if (names) nsExit(); capsaExit(); }
    } sessions;
    std::map<u64,std::string> names;
    progress.phase="正在扫描系统相册";
    report(progress);
    auto& sent=progress.sent;
    auto& skipped=progress.skipped;
    auto& failed=progress.failed;
    std::vector<CapsAlbumEntry> album;
    std::vector<unsigned char> bytes;
    for (auto storage : {CapsAlbumStorage_Nand,CapsAlbumStorage_Sd}) {
        u64 count=0,actual=0;
        if (R_FAILED(capsaGetAlbumFileCount(storage,&count)) || count>100000) { ++progress.scanErrors; continue; }
        if (!count) continue;
        std::vector<CapsAlbumEntry> files(count);
        if (R_FAILED(capsaGetAlbumFileList(storage,&actual,files.data(),count)) || actual>count) { ++progress.scanErrors; continue; }
        files.resize(actual);
        for (const auto& item:files) {
            if (stop) return {};
            const auto& id=item.file_id;
            const bool movie=id.content==CapsContentType_Movie || id.content==CapsContentType_ExtraMovie;
            if (!movie && id.content!=CapsContentType_Screenshot) continue;
            ++(movie ? progress.movies : progress.photos);
            ++(storage==CapsAlbumStorage_Nand ? progress.internal : progress.sd);
            album.push_back(item);
        }
    }
    progress.phase="正在比对文件";
    report(progress);
    for (const auto& item:album) {
            if (stop) return {};
            const auto& id=item.file_id;
            const bool movie=id.content!=CapsContentType_Screenshot;
            if (progress.done()%16==0) report(progress);
            const auto& d=id.datetime;
            char path[90];
            snprintf(path,sizeof(path),"%016llX/%04u%02u%02u-%02u%02u%02u-%03u-%u%s",
                (unsigned long long)id.application_id,d.year,d.month,d.day,d.hour,d.minute,d.second,d.id,id.storage,
                movie ? (id.content==CapsContentType_ExtraMovie ? "-extra.mp4" : ".mp4") : ".jpg");
            struct Movie {
                u64 stream=0;
                bool open=false;
                ~Movie(){ if (open) capsaCloseAlbumMovieStream(stream); }
            } clip;
            u64 size=item.size;
            if (movie) {
                clip.open=R_SUCCEEDED(capsaOpenAlbumMovieStream(&clip.stream,&id));
                if (!clip.open || R_FAILED(capsaGetAlbumMovieStreamSize(clip.stream,&size)) || !size) {
                    ++failed;
                    continue;
                }
            }
            auto old=existing.find(path);
            if (old!=existing.end()) {
                if (old->second==size) ++skipped; else ++failed;
                continue;
            }
            if (!size || (!movie && size>8*1024*1024)) { ++failed; continue; }
            if (!names.count(id.application_id)) names[id.application_id]=sessions.names?albumTitle(id.application_id):"";
            const auto& title=names.at(id.application_id);
            progress.phase=movie ? "正在上传录像" : "正在上传截图";
            progress.detail=(title.empty() ? std::string(path,16) : title)+" · "+(path+17);
            report(progress);
            std::unique_ptr<char,decltype(&curl_free)> escaped(curl_easy_escape(handle.get(),title.c_str(),title.size()),curl_free);
            if (!escaped) throw std::bad_alloc();
            auto url=std::string("https://192.168.137.1:17833/shots/")+path+"?name="+escaped.get();
            constexpr u64 chunk=1024*1024;
            u64 offset=0;
            if (movie) {
                auto part=existing.find(std::string(path)+"."+std::to_string(size)+".part");
                if (part!=existing.end() && part->second<size) offset=part->second/chunk*chunk;
            }
            bytes.resize(movie ? chunk : size);
            while (offset<size && !stop) {
                // libnx movie reads require 256 KiB alignment, including the padded final read.
                u64 used=0;
                auto result=movie ? capsaReadMovieDataFromAlbumMovieReadStream(clip.stream,offset,bytes.data(),chunk,&used)
                                  : capsaLoadAlbumFile(&id,&used,bytes.data(),bytes.size());
                u64 length=std::min<u64>(size-offset,bytes.size());
                if (R_FAILED(result) || used<length) break;
                auto route=url;
                if (movie) route+="&offset="+std::to_string(offset)+"&size="+std::to_string(size);
                curl_easy_setopt(handle.get(),CURLOPT_URL,route.c_str());
                curl_easy_setopt(handle.get(),CURLOPT_POSTFIELDSIZE,static_cast<long>(length));
                curl_easy_setopt(handle.get(),CURLOPT_POSTFIELDS,bytes.data());
                if (!perform()) { ++failed; report(progress); return "相册同步 · 传输中断，稍后重试"; }
                if (!json::parse(body).value("saved",false)) break;
                offset+=length;
                progress.bytes+=length;
                if (movie) {
                    progress.phase="正在上传录像 "+std::to_string(offset*100/size)+"%";
                    report(progress);
                }
            }
            if (offset==size) ++sent; else ++failed;
            progress.phase="正在比对文件";
            progress.detail.clear();
            report(progress);
    }
    report(progress);
    if (progress.scanErrors) return "相册同步 · 存储扫描不完整";
    if (failed) return "相册同步 · 部分文件未备份";
    return sent ? "相册同步 · 新增 "+std::to_string(sent)+" 项" : "相册同步 · 已是最新";
}
#endif

std::optional<Media> Media::loadHotspot(const fs::path& config) {
#ifdef __SWITCH__
    const auto address = networkAddress();
    const auto* octets = reinterpret_cast<const unsigned char*>(&address);
    // Windows Mobile Hotspot's default Internet Connection Sharing subnet.
    if (octets[0] != 192 || octets[1] != 168 || octets[2] != 137 || octets[3] < 2 || octets[3] == 255)
        return std::nullopt;
#else
    (void)config;
    return std::nullopt;
#endif
    std::ifstream input(config);
    if (!input) return std::nullopt;
    const auto info = json::parse(input);
    Media media = fromSettings({"https://192.168.137.1:17832/", info.at("api_key").get<std::string>()});
    const auto ca = config.parent_path() / "hotspot-ca.pem";
    if (!fs::is_regular_file(ca)) return std::nullopt;
    media.localCA = ca.u8string();
    return media;
}

Media Media::fromSettings(const MediaSettings& config) {
    Media media;
    media.base = config.baseUrl;
    media.key = config.apiKey;
    if (media.base.compare(0, 8, "https://") || media.base.size() > 512
        || media.base.find_first_of("\r\n\t @?#\\") != std::string::npos
        || media.key.size() < 16 || media.key.size() > 180
        || media.key.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._~-") != std::string::npos)
        throw std::runtime_error("媒体连接设置无效");
    if (media.base.back() != '/') media.base += '/';
    return media;
}

std::string Media::get(const std::string& path, const std::string* data, long timeout) const {
    const std::string auth = "Authorization: Bearer " + key;
    Headers headers(curl_slist_append(nullptr, auth.c_str()), curl_slist_free_all);
    if (!headers) throw std::runtime_error("无法设置媒体连接");
    if (data && !curl_slist_append(headers.get(), "Content-Type: application/json"))
        throw std::runtime_error("无法设置进度请求");
    auto handle = request(base + path, headers, localCA);
    std::string body;
    curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT, timeout ? timeout : localCA.empty() ? 16L : 4L);
    if (data) {
        curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, data->c_str());
        curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(data->size()));
    }
    curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &body);
    const auto result = curl_easy_perform(handle.get());
    long status = 0;
    curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status == 401) throw std::runtime_error("媒体密钥无效");
    if (result != CURLE_OK || status != 200) throw std::runtime_error("暂时连不上片库");
    return body;
}

std::vector<Episode> Media::videos() const {
    return parseVideos(json::parse(get("videos")));
}

std::vector<ProgressEntry> Media::watchProgress(const std::string& id) const {
    if (isHotspot() || (!id.empty() && !remoteId(id))) throw std::runtime_error("无效的观看进度地址");
    const auto response = json::parse(get(id.empty() ? "video-progress" : "video-progress?id=" + id,
        nullptr, id.empty() ? 5L : 3L));
    const auto& items = response.at("entries");
    if (!items.is_array() || items.size() > 401) throw std::runtime_error("观看进度格式无效");
    std::vector<ProgressEntry> result;
    for (const auto& item : items) {
        auto video = item.at("id").get<std::string>();
        const auto position = item.at("position_ms").get<std::int64_t>();
        const auto duration = item.at("duration_ms").get<std::int64_t>();
        const auto updated = item.at("updated_ms").get<std::int64_t>();
        const auto finished = item.at("completed").get<bool>();
        constexpr std::int64_t limit = 315360000000LL;
        if (!remoteId(video) || (!id.empty() && video != id) || position < 0 || position > limit ||
            duration < 0 || duration > limit || (duration && position > duration) || updated < 1 ||
            (finished && position != 0)) continue;
        result.push_back({std::move(video), item.at("title").get<std::string>(),
            {static_cast<int>(position / 1000), static_cast<int>(duration / 1000), finished, updated}});
    }
    return result;
}

void Media::uploadProgress(const std::vector<ProgressEntry>& entries) const {
    if (isHotspot() || entries.empty() || entries.size() > 3) throw std::runtime_error("无效的观看进度请求");
    auto items = json::array();
    for (const auto& entry : entries) {
        std::string title;
        std::size_t characters = 0;
        for (const unsigned char ch : entry.title) {
            if ((ch & 0xc0) != 0x80 && ++characters > 240) break;
            title += ch < 32 ? ' ' : static_cast<char>(ch);
        }
        const auto& p = entry.progress;
        items.push_back({{"id", entry.id}, {"title", title.empty() ? entry.id : title},
            {"position_ms", p.finished ? 0 : std::int64_t{p.position} * 1000},
            {"duration_ms", std::int64_t{p.duration} * 1000}, {"completed", p.finished},
            {"updated_ms", p.updatedMs}});
    }
    const auto data = json{{"entries", std::move(items)}}.dump();
    if (!json::parse(get("video-progress", &data, 5L)).value("accepted", false))
        throw std::runtime_error("服务器未接受观看进度");
}

std::vector<SharedFile> Media::files(const std::string& path) const {
    std::string route = "files";
    if (!path.empty()) {
        auto verified = checkedPath(path);
        std::unique_ptr<char, decltype(&curl_free)> encoded(
            curl_easy_escape(nullptr, verified.c_str(), verified.size()), curl_free);
        if (!encoded) throw std::runtime_error("无法读取共享目录");
        route += "?path=";
        route += encoded.get();
    }
    auto list = json::parse(get(route));
    if (!list.is_array()) throw std::runtime_error("共享目录格式无效");
    std::vector<SharedFile> rows;
    for (const auto& row : list) {
        auto name = checkedPath(row.at("name").get<std::string>());
        if (name.find('/') != std::string::npos) continue;
        rows.push_back({std::move(name), row.at("directory").get<bool>(), row.at("size").get<std::uintmax_t>()});
    }
    return rows;
}

std::vector<unsigned char> Media::picture(const std::string& path, std::uintmax_t size,
                                         const std::atomic<bool>& cancel) const {
    checkedPath(path);
    if (!pictureName(path) || !size || size > 64ULL*1024*1024) throw std::runtime_error("图片过大或格式无效");
    std::unique_ptr<char, decltype(&curl_free)> encoded(curl_easy_escape(nullptr, path.c_str(), path.size()), curl_free);
    Headers headers(curl_slist_append(nullptr, ("Authorization: Bearer " + key).c_str()), curl_slist_free_all);
    if (!encoded || !headers) throw std::runtime_error("无法建立连接");
    auto handle = request(base + "files/content?path=" + encoded.get(), headers, localCA);
    struct Buffer { std::vector<unsigned char> data; size_t used; const std::atomic<bool>& cancel; };
    Buffer buffer{std::vector<unsigned char>(size), 0, cancel};
    curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT, 180L);
    curl_easy_setopt(handle.get(), CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(handle.get(), CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(handle.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(handle.get(), CURLOPT_XFERINFODATA, &buffer);
    curl_easy_setopt(handle.get(), CURLOPT_XFERINFOFUNCTION,
        +[](void* data, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            return static_cast<Buffer*>(data)->cancel.load() ? 1 : 0;
        });
    curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &buffer);
    curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION,
        +[](char* data, size_t unit, size_t count, void* opaque) -> size_t {
            auto& b = *static_cast<Buffer*>(opaque);
            if (b.cancel || !unit || count > (b.data.size()-b.used)/unit) return 0;
            std::memcpy(b.data.data()+b.used, data, unit*count);
            b.used += unit*count;
            return unit*count;
        });
    auto result = curl_easy_perform(handle.get());
    long status = 0;
    curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
    if (result != CURLE_OK || status != 200 || buffer.used != size) throw std::runtime_error("图片读取失败");
    return std::move(buffer.data);
}

std::string Media::videoUrl(const Episode& video) const {
    if (!remoteId(video.id)) throw std::runtime_error("视频标识无效");
    return base + "videos/" + video.id + "/content";
}

std::string Media::playbackOptions(int position) const {
    std::string options = "network-timeout=25,tls-verify=yes";
#ifdef __SWITCH__
    options += ",tls-ca-file=romfs:/hub/ca.pem";
#endif
    if (!localCA.empty()) options = "network-timeout=8,tls-verify=yes,tls-ca-file=" + localCA;
    return options + ",http-header-fields=Authorization: Bearer " + key
        + ",start=" + std::to_string(position);
}

fs::path partialPath(const fs::path& target) {
    return target.parent_path() / fs::u8path(target.filename().u8string() + ".chunks");
}

fs::path tailPath(const fs::path& target) {
    return fs::u8path(target.u8string() + ".tail");
}

std::uintmax_t cachedTailSize(const fs::path& target, std::uintmax_t size) {
    if (size < largeVideoSize) return 0;
    std::error_code error;
    const auto length = fs::file_size(tailPath(target), error);
    return !error && length == downloadTailSize ? length : 0;
}

std::uintmax_t cachedBodySize(const fs::path& target, std::uintmax_t size) {
    return PartialCache::progress(partialPath(target), bodySize(size));
}

bool Media::cache(const Episode& video, const fs::path& target, Download& state) const {
    if (video.size > std::numeric_limits<std::int64_t>::max()) return false;
    std::error_code error;
    fs::create_directories(target.parent_path(), error);
    if (error) return false;
    auto partial = partialPath(target);
    const auto end = bodySize(video.size);
    if (!end || video.size > (std::uintmax_t{1} << 40)) return false;
    auto& file = *state.partial;
    if (!file.open(partial, end, false, video.size)) return false;
    ClosePartial close{file};
    state.bytes = file.bytes();
    const auto cleanup = [&] {
        std::error_code ignored;
        for (int slot : {0, 1}) fs::remove(PartialCache::index(partial, slot), ignored);
        fs::remove(tailPath(target), ignored);
    };
    {
        const std::string auth = "Authorization: Bearer " + key;
        Headers headers(curl_slist_append(nullptr, auth.c_str()), curl_slist_free_all);
        if (!headers) return false;
        const auto url = videoUrl(video);
        const bool hotspot = !localCA.empty();
        auto handle = request(url, headers, localCA);
        const auto signaling = mediaSignaling(base, key, video.id, &state.signalStatus);
        MediaPeer peer(video.id, signaling), extraPeer(video.id, signaling);
        const auto stopped = [&state] { return state.paused.load(); };
        if (hotspot) state.route = Download::Route::Hotspot;
        if (end < video.size && !cachedTailSize(target, video.size) && !state.paused)
            fetchTail(handle.get(), state, target, video.size, peer);
        state.tailBytes = cachedTailSize(target, video.size);
        Curl extra(nullptr, curl_easy_cleanup);
        RelayPlan plan(state.bytes);
        std::size_t attemptsWithoutProgress = 0;
        constexpr auto block = PartialCache::block;
        // Both transports use the same validity map. A relay fallback skips
        // blocks that arrived early on the other WebRTC connection.
        auto missing = [&](std::uintmax_t at) {
            const auto& bits = file.snapshot();
            while (at < end && bits[at / block]) at += block;
            const auto first = std::min(at, end);
            while (at < end && at - first < downloadRangeSize && !bits[at / block] &&
                (at == first || !file.hasFragment(at))) at += block;
            return std::make_pair(first, std::min(at, end));
        };
        std::uintmax_t cursor = 0;
        while (!state.paused && state.bytes < end) {
            const auto directLimit = hotspot ? 0 : state.route == Download::Route::Connecting ? peer.connect(stopped) : peer.probe(stopped);
            if (directLimit >= block) {
                direct::Window window(state, end, file);
                if (!window.run(peer, directLimit, extraPeer)) return false;
                state.retries = 0;
                attemptsWithoutProgress = 0;
                plan = RelayPlan(state.bytes);
                cursor = 0;
                continue;
            }
            state.route = hotspot ? Download::Route::Hotspot : Download::Route::Relay;
            const auto before = state.networkBytes.load();
            const auto [first, last] = missing(cursor);
            if (first == last) return false;
            cursor = first;
            const auto next = missing(last);
            std::atomic<bool> stopExtra{false};
            std::future<bool> ahead;
            const bool parallel = (hotspot || plan.parallel()) && !state.playbackActive && next.first < next.second;
            // Choose the test offset before any worker starts changing the validity map.
            const auto checkAt = parallel ? missing(next.second).first : next.first;
            if (parallel) {
                if (!extra) extra = request(url, headers, localCA);
                ahead = std::async(std::launch::async, [&, next] {
                    std::vector<char> buffer(next.second - next.first);
                    Transfer t{extra.get(), state, next.first, next.second, buffer.data(), &stopExtra, {}};
                    fetchBody(t, video.size, file);
                    return !t.writeError;
                });
            }
            std::vector<char> buffer(last - first);
            Transfer transfer{handle.get(), state, first, last, buffer.data(), nullptr, {}};
            bool acceptable;
            {
                DirectCheck check{peer, state, file, checkAt, end};
                if (!hotspot) transfer.reconnect = &check;
                acceptable = fetchBody(transfer, video.size, file);
            }
            if (!acceptable || transfer.directReady || transfer.position < last) stopExtra = true;
            if (ahead.valid() && !ahead.get()) return false;
            if (!acceptable) return false;
            if (transfer.directReady) continue;
            if (state.networkBytes > before) {
                attemptsWithoutProgress = 0;
                state.retries = 0;
            } else if (!state.paused) {
                constexpr std::array retrySeconds{2, 4, 8, 12};
                const auto index = std::min(attemptsWithoutProgress, retrySeconds.size() - 1);
                attemptsWithoutProgress = index + 1;
                state.route = Download::Route::Retrying;
                ++state.retries;
                for (int tick = 0; tick < retrySeconds[index] * 10 && !state.paused; ++tick) {
                    if (!hotspot && tick % 5 == 0 && peer.probe(stopped) >= block) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
            plan.update(state.bytes, state.playbackActive);
        }
        if (!file.close() || state.paused || state.bytes != end) return false;
        if (end < video.size) {
            if (!state.tailBytes) {
                if (hotspot) state.route = Download::Route::Hotspot;
                MediaPeer retry(video.id, signaling);
                fetchTail(handle.get(), state, target, video.size, retry);
                state.tailBytes = cachedTailSize(target, video.size);
                if (!state.tailBytes || state.paused) return false;
            }
            std::ifstream tail(tailPath(target), std::ios::binary);
            std::fstream body(partial, std::ios::binary | std::ios::in | std::ios::out);
            body.seekp(end);
            std::vector<char> data(downloadTailSize);
            if (!tail.read(data.data(), data.size()) || !body.write(data.data(), data.size())) return false;
            body.close();
            if (!body) return false;
        }
        if (fs::file_size(partial, error) != video.size || error) return false;
    }
    if (state.paused) return false;
    state.verifying = true;
    const auto verification = verify(partial, video.id, state.paused);
    if (verification != Verification::Match || state.paused) {
        if (verification == Verification::Mismatch && !state.paused) {
            fs::remove(partial, error);
            cleanup();
        }
        return false;
    }
    fs::rename(partial, target, error);
    if (error) return false;
    cleanup();
    return true;
}

const char* benchmarkLabel(CacheBenchmark mode) {
    switch (mode) {
        case CacheBenchmark::Single: return "单路直连";
        case CacheBenchmark::Pair: return "双路并行";
        case CacheBenchmark::Relay: return "cpolar 中转";
        case CacheBenchmark::Hotspot: return "热点局域网";
    }
    return "";
}

namespace {
using BenchmarkClock = std::chrono::steady_clock;
constexpr auto benchmarkTime = std::chrono::seconds(15);

struct BenchmarkSample {
    PartialCache& output;
    const std::uintmax_t limit;
    BenchmarkClock::time_point started = BenchmarkClock::now();
    std::mutex writer;
    std::uintmax_t bytes = 0;
    std::array<std::uintmax_t, 3> intervals{};
    std::chrono::milliseconds last{};
    BenchmarkClock::duration writeTime{};
    std::atomic<bool> failed{false};

    BenchmarkSample(PartialCache& output, std::uintmax_t limit) : output(output), limit(limit) {}
    bool expired() const { return BenchmarkClock::now() - started >= benchmarkTime; }

    bool put(std::uintmax_t at, const char* data, std::size_t length) {
        std::lock_guard lock(writer);
        if (expired() || failed) return false;
        const auto before = BenchmarkClock::now();
        if (!output.put(at, data, length)) {
            failed = true;
            return false;
        }
        const auto now = BenchmarkClock::now();
        writeTime += now - before;
        last = std::chrono::duration_cast<std::chrono::milliseconds>(now - started);
        intervals[std::min<std::size_t>(std::max<std::int64_t>(0, last.count() - 1) / 5000,
            intervals.size() - 1)] += length;
        bytes += length;
        return true;
    }

    std::string report(CacheBenchmark mode, double connect, bool interrupted, const std::string& route) const {
        using Seconds = std::chrono::duration<double>;
        const double elapsed = std::max(.001, bytes == limit ? Seconds(last).count() :
            Seconds(std::min(BenchmarkClock::now() - started,
                std::chrono::duration_cast<BenchmarkClock::duration>(benchmarkTime))).count());
        std::ostringstream out;
        out << std::fixed << std::setprecision(2) << benchmarkLabel(mode) << "  "
            << bytes / 1000000.0 / elapsed << " MB/s"
            << " · " << bytes / 1048576.0 << " MiB / " << elapsed << " 秒\n"
            << "建连 " << connect << " 秒 · 写卡 " << Seconds(writeTime).count() << " 秒";
        if (!route.empty()) out << " · " << route;
        out << "\n每 5 秒 MB/s";
        for (std::size_t i = 0; i < intervals.size() && elapsed > i * 5; ++i)
            out << "  " << intervals[i] / 1000000.0 / std::min(5.0, elapsed - i * 5);
        if (interrupted || failed) out << "\n传输提前中断，结果仅计已写入的数据";
        return out.str();
    }
};

struct BenchmarkBlock {
    BenchmarkSample& sample;
    std::uintmax_t at;
    std::uintmax_t end;
    std::vector<char> data;

    bool receive(const char* input, std::size_t size) {
        if (size > end - at - data.size()) return false;
        while (size) {
            const auto block = std::min(PartialCache::block, end - at);
            const auto take = std::min<std::size_t>(size, block - data.size());
            data.insert(data.end(), input, input + take);
            input += take;
            size -= take;
            if (data.size() != block) continue;
            if (!sample.put(at, data.data(), data.size())) return false;
            at += block;
            data.clear();
        }
        return true;
    }
};
}

std::string Media::benchmark(const Episode& video, CacheBenchmark mode, const fs::path& scratch,
    const std::atomic<bool>& cancelled) const {
    using Seconds = std::chrono::duration<double>;
    if (!remoteId(video.id) || !video.size || (mode == CacheBenchmark::Hotspot) != isHotspot())
        throw std::runtime_error("当前连接不能运行该项测速");
    const auto limit = std::min<std::uintmax_t>(video.size, (mode == CacheBenchmark::Relay ? 32 : 48) * 1048576ULL);
    const auto file = scratch / "sample.chunks";
    struct Cleanup {
        fs::path file;
        void clear() const {
            std::error_code ignored;
            fs::remove(file, ignored);
            for (int slot : {0, 1}) fs::remove(PartialCache::index(file, slot), ignored);
        }
        ~Cleanup() { clear(); }
    } cleanup{file};
    fs::create_directories(scratch);
    cleanup.clear();
    if (fs::space(scratch).available < limit + 8 * 1048576ULL)
        throw std::runtime_error("SD 卡可用空间不足");
    PartialCache output;
    if (!output.open(file, limit)) throw std::runtime_error("无法创建测速样本");
    BenchmarkSample sample(output, limit);
    const auto connecting = BenchmarkClock::now();
    const auto stop = [&] { return cancelled.load(); };
    const auto stopTransfer = [&] { return stop() || sample.expired() || sample.failed; };
    double setup = 0;
    bool interrupted = false;
    std::string route;

    if (mode == CacheBenchmark::Single || mode == CacheBenchmark::Pair) {
        const bool parallel = mode == CacheBenchmark::Pair;
        const auto count = (limit + PartialCache::block - 1) / PartialCache::block;
        if (parallel && count < 2) throw std::runtime_error("原片太小，无法测试双路");
        std::atomic<long> primaryStatus{0}, secondaryStatus{0};
        MediaPeer primary(video.id, mediaSignaling(base, key, video.id, &primaryStatus));
        MediaPeer secondary(video.id, mediaSignaling(base, key, video.id, &secondaryStatus));
        std::future<std::uintmax_t> second;
        if (parallel) second = std::async(std::launch::async, [&] { return secondary.connect(stop); });
        auto window = primary.connect(stop) / PartialCache::block;
        if (parallel) window = std::min(window, second.get() / PartialCache::block);
        if (!window) {
            const auto code = primaryStatus == 503 || secondaryStatus == 503 ? 503L :
                std::max(primaryStatus.load(), secondaryStatus.load());
            throw std::runtime_error(code >= 400 ? "无法建立直连 · HTTP " + std::to_string(code) : "无法建立 WebRTC 直连");
        }
        window = std::min(window, parallel ? std::min<std::uintmax_t>(32, count / 2) : count);
        route = primary.candidateTypes();
        if (parallel) route += " + " + secondary.candidateTypes();
        sample.started = BenchmarkClock::now();
        setup = Seconds(sample.started - connecting).count();
        std::atomic<std::uintmax_t> next{window * (parallel ? 2 : 1)};
        const auto lane = [&](MediaPeer& peer, std::uintmax_t first) {
            for (; first < count && !stopTransfer(); first = next.fetch_add(window)) {
                const auto at = first * PartialCache::block;
                const auto end = std::min(limit, (first + window) * PartialCache::block);
                BenchmarkBlock sink{sample, at, end, {}};
                sink.data.reserve(PartialCache::block);
                if (!peer.fetch(at, end - at,
                        [&](const char* data, std::size_t length) { return sink.receive(data, length); },
                        stopTransfer)) return stopTransfer();
            }
            return true;
        };
        std::future<bool> extra;
        if (parallel) extra = std::async(std::launch::async, [&] { return lane(secondary, window); });
        const auto ok = lane(primary, 0);
        interrupted = !(parallel ? extra.get() && ok : ok);
    } else {
        Headers headers(curl_slist_append(nullptr, ("Authorization: Bearer " + key).c_str()), curl_slist_free_all);
        if (!headers) throw std::runtime_error("无法设置测速连接");
        auto curl = request(mode == CacheBenchmark::Relay ? base + "cache-benchmark?id=" + video.id :
            videoUrl(video), headers, localCA);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 27L);
        if (mode == CacheBenchmark::Hotspot)
            curl_easy_setopt(curl.get(), CURLOPT_RANGE, ("0-" + std::to_string(limit - 1)).c_str());
        struct RequestState {
            CURL* curl;
            RangeResponse response;
            BenchmarkBlock sink;
            const std::atomic<bool>& cancelled;
            bool received = false;
        } transfer{curl.get(), {"bytes 0-" + std::to_string(limit - 1) + "/" + std::to_string(video.size)},
            {sample, 0, limit, {}}, cancelled};
        transfer.sink.data.reserve(PartialCache::block);
        curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, readRangeHeader);
        curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &transfer.response);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &transfer);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION,
            +[](char* data, std::size_t size, std::size_t n, void* context) -> std::size_t {
                auto& t = *static_cast<RequestState*>(context);
                if (!t.received) {
                    long code = 0;
                    curl_easy_getinfo(t.curl, CURLINFO_RESPONSE_CODE, &code);
                    if (code != 206 || !t.response.matched) return 0;
                    t.received = true;
                    t.sink.sample.started = BenchmarkClock::now();
                }
                return !t.cancelled && t.sink.receive(data, size * n) ? size * n : 0;
            });
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &transfer);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION,
            +[](void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
                const auto& t = *static_cast<RequestState*>(context);
                return t.cancelled || (t.received && t.sink.sample.expired());
            });
        const auto result = curl_easy_perform(curl.get());
        long code = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &code);
        if (!transfer.received)
            throw std::runtime_error("未收到有效的测速分段 · HTTP " + std::to_string(code));
        setup = Seconds(sample.started - connecting).count();
        interrupted = result != CURLE_OK && !stopTransfer();
    }
    const auto beforeClose = BenchmarkClock::now();
    if (!output.close()) sample.failed = true;
    sample.writeTime += BenchmarkClock::now() - beforeClose;
    return sample.report(mode, setup, interrupted, route);
}

std::vector<Episode> savedCatalog(const fs::path& file) {
    for (const auto& candidate : {file, fs::u8path(file.u8string() + ".previous")}) {
        std::ifstream input(candidate);
        if (!input) continue;
        try {
            return parseVideos(json::parse(input), true);
        } catch (const std::exception&) {
        }
    }
    return {};
}

bool saveCatalog(const fs::path& file, const std::vector<Episode>& episodes) {
    std::error_code error;
    fs::create_directories(file.parent_path(), error);
    if (error) return false;
    json list = json::array();
    for (const auto& row : episodes) {
        if (!remoteId(row.id)) continue;
        list.push_back({{"localOnly", row.localOnly}, {"id", row.id}, {"title", row.relativePath}, {"size", row.size},
                        {"container", row.container}});
    }
    const auto pending = fs::u8path(file.u8string() + ".pending");
    const auto backup = fs::u8path(file.u8string() + ".previous");
    std::ofstream output(pending, std::ios::trunc);
    output << list;
    output.close();
    if (!output) return false;
    if (fs::exists(file, error)) {
        fs::remove(backup, error);
        if (error) return false;
        fs::rename(file, backup, error);
    }
    if (error) return false;
    fs::rename(pending, file, error);
    return !error;
}

}
