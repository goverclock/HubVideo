#include "utils/hub_stream.hpp"

#ifndef MPV_BUNDLE_DLL
#include <mutex>
#include <utility>

namespace hub {
namespace {

std::mutex streamMutex;
std::weak_ptr<StreamInput> pending;
std::uint64_t streamNumber = 0;

int openHubStream(void*, char* uri, mpv_stream_cb_info* info) {
    try {
        std::shared_ptr<StreamInput> source;
        {
            std::lock_guard<std::mutex> guard(streamMutex);
            source = pending.lock();
        }
        if (!source || source->uri != uri || *source->cancelled) return MPV_ERROR_LOADING_FAILED;
        auto stream = source->media
            ? source->media->openStream(source->episode, source->cancelled, source->cache, source->download)
            : MediaStream::fromCache(source->episode, source->cancelled, source->cache, source->download);
        info->cookie = stream.release();
        info->read_fn = [](void* cookie, char* buffer, std::uint64_t length) -> std::int64_t {
            try {
                return static_cast<MediaStream*>(cookie)->read(buffer, length);
            } catch (...) {
                return -1;
            }
        };
        info->seek_fn = [](void* cookie, std::int64_t offset) -> std::int64_t {
            return static_cast<MediaStream*>(cookie)->seek(offset);
        };
        info->size_fn = [](void* cookie) -> std::int64_t { return static_cast<MediaStream*>(cookie)->size(); };
        info->close_fn = [](void* cookie) { delete static_cast<MediaStream*>(cookie); };
        info->cancel_fn = [](void* cookie) { static_cast<MediaStream*>(cookie)->cancel(); };
        return 0;
    } catch (...) {
        return MPV_ERROR_LOADING_FAILED;
    }
}

}

std::shared_ptr<StreamInput> openPlayerStream(std::optional<Media> media, Episode episode,
    std::filesystem::path cache, std::shared_ptr<Download> download) {
    std::lock_guard<std::mutex> guard(streamMutex);
    auto url = "hubmedia://" + std::to_string(++streamNumber) + episode.extension();
    auto source = std::make_shared<StreamInput>(StreamInput{std::move(media), std::move(episode),
        std::move(url), std::make_shared<std::atomic<bool>>(false),
        std::move(cache), std::move(download)});
    pending = source;
    return source;
}

int registerStream(mpv_handle* player) {
    return mpv_stream_cb_add_ro(player, "hubmedia", nullptr, openHubStream);
}

}
#endif
