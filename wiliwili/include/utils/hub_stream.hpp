#pragma once

#include "utils/hub_media.hpp"

#ifndef MPV_BUNDLE_DLL
#include <mpv/stream_cb.h>

namespace hub {

struct StreamInput {
    std::optional<Media> media;
    Episode episode;
    std::string uri;
    std::shared_ptr<std::atomic<bool>> cancelled;
    std::filesystem::path cache;
    std::shared_ptr<Download> download;
};

std::shared_ptr<StreamInput> openPlayerStream(std::optional<Media> media, Episode episode,
    std::filesystem::path cache, std::shared_ptr<Download> download);
int registerStream(mpv_handle* player);

}
#endif
