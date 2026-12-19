#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace hub {

class MediaPeer {
public:
    using Stop = std::function<bool()>;
    using Write = std::function<bool(const char*, std::size_t)>;

    struct Answer {
        std::string sdp;
        std::uintmax_t maxRange = 0;
    };
    using Signal = std::function<Answer(const std::string&, const Stop&)>;

    MediaPeer(std::string id, Signal signal);
    ~MediaPeer();

    std::uintmax_t connect(const Stop& stop);
    std::uintmax_t probe(const Stop& stop);
    bool fetch(std::uintmax_t offset, std::uintmax_t length, const Write& write, const Stop& stop);
    std::string candidateTypes() const;
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}
