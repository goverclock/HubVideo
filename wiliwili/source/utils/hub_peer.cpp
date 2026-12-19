#include "utils/hub_peer.hpp"

#ifdef HUB_WEBRTC
#include <rtc/rtc.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <utility>
#ifdef __SWITCH__
#include <arpa/inet.h>
#include <switch.h>
#endif
#endif

namespace hub {

#ifdef HUB_WEBRTC
namespace peer_detail {
using nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto maxPeerRange = 32 * 1024 * 1024;

struct PeerEvents {
    explicit PeerEvents(std::string id) : id(std::move(id)) {}

    void receive(rtc::message_variant message) {
        std::lock_guard lock(mutex);
        if (failed) return;
        if (auto* text = std::get_if<std::string>(&message); text && expectingHeader && text->size() <= 256) {
            const auto header = json::parse(*text, nullptr, false);
            if (header.is_object() && header.contains("id") && header["id"] == id && header.contains("at") &&
                header["at"].is_number_unsigned() && header["at"] == offset && header.contains("n") &&
                header["n"].is_number_unsigned() && header["n"] == remaining) {
                expectingHeader = false;
                changed.notify_all();
                return;
            }
        } else if (auto* bytes = std::get_if<rtc::binary>(&message);
                   bytes && !expectingHeader && !bytes->empty() && bytes->size() <= remaining) {
            remaining -= bytes->size();
            pending.emplace_back(std::move(*bytes));
            changed.notify_all();
            return;
        }
        failed = true;
        changed.notify_all();
    }

    template<class Condition>
    bool wait(std::unique_lock<std::mutex>& lock, Clock::time_point deadline, const MediaPeer::Stop& stop,
        const Condition& ready) {
        while (!failed && !stop() && !ready() && Clock::now() < deadline)
            changed.wait_until(lock, std::min(deadline, Clock::now() + 100ms));
        return !failed && !stop() && ready();
    }

    const std::string id;
    std::mutex mutex;
    std::condition_variable changed;
    bool gathered = false;
    bool open = false;
    bool failed = false;
    bool expectingHeader = false;
    std::uintmax_t offset = 0;
    std::uintmax_t remaining = 0;
    std::deque<rtc::binary> pending;
};

rtc::Configuration peerConfig() {
    rtc::Configuration config;
    config.disableAutoNegotiation = true;
    config.iceServers.emplace_back("stun:stun.cloudflare.com:3478");
#ifdef __SWITCH__
    in_addr address{};
    char ip[INET_ADDRSTRLEN];
    if (R_SUCCEEDED(nifmGetCurrentIpAddress(&address.s_addr)) && address.s_addr &&
        inet_ntop(AF_INET, &address, ip, sizeof(ip)))
        config.bindAddress = ip;
#endif
    return config;
}

struct PeerSession {
    explicit PeerSession(const std::string& id) : events(std::make_shared<PeerEvents>(id)),
        connection(std::make_shared<rtc::PeerConnection>(peerConfig())),
        channel(connection->createDataChannel("hub-original-v1")) {
        std::weak_ptr<PeerEvents> callbacks = events;
        connection->onGatheringStateChange([callbacks](rtc::PeerConnection::GatheringState state) {
            if (state != rtc::PeerConnection::GatheringState::Complete) return;
            if (auto shared = callbacks.lock()) {
                std::lock_guard lock(shared->mutex);
                shared->gathered = true;
                shared->changed.notify_all();
            }
        });
        channel->onOpen([callbacks] {
            if (auto shared = callbacks.lock()) {
                std::lock_guard lock(shared->mutex);
                shared->open = true;
                shared->changed.notify_all();
            }
        });
        auto fail = [callbacks] {
            if (auto shared = callbacks.lock()) {
                std::lock_guard lock(shared->mutex);
                shared->failed = true;
                shared->changed.notify_all();
            }
        };
        channel->onClosed(fail);
        channel->onError([fail](const std::string&) { fail(); });
        channel->onMessage([callbacks](rtc::message_variant message) {
            if (auto shared = callbacks.lock()) shared->receive(std::move(message));
        });
    }

    ~PeerSession() {
        // Reset the SCTP stream before tearing down the transport. This lets
        // the desktop close its channel and release its download slot.
        try { channel->close(); } catch (const std::exception&) {}
        try { connection->close(); } catch (const std::exception&) {}
    }

    std::shared_ptr<PeerEvents> events;
    std::shared_ptr<rtc::PeerConnection> connection;
    std::shared_ptr<rtc::DataChannel> channel;
    std::uintmax_t limit = 0;
};
} // namespace peer_detail

using peer_detail::Clock;
using peer_detail::PeerSession;
using peer_detail::json;
using peer_detail::maxPeerRange;
using namespace std::chrono_literals;

struct MediaPeer::Impl {
    Impl(std::string id, Signal signal) : id(std::move(id)), signal(std::move(signal)) {}

    void retry() {
        session.reset();
        constexpr std::array delays{2s, 4s, 8s, 12s};
        retryAt = Clock::now() + delays[std::min(failures++, delays.size() - 1)];
    }

    std::string id;
    Signal signal;
    std::unique_ptr<PeerSession> session;
    Clock::time_point retryAt{};
    std::size_t failures = 0;
    std::atomic<bool> cancelProbe{false};
    std::future<std::uintmax_t> pendingProbe;
};

MediaPeer::MediaPeer(std::string id, Signal signal) : impl(std::make_unique<Impl>(std::move(id), std::move(signal))) {}
MediaPeer::~MediaPeer() {
    impl->cancelProbe = true;
    if (impl->pendingProbe.valid()) impl->pendingProbe.wait();
}

std::uintmax_t MediaPeer::connect(const Stop& stop) {
    if (stop() || Clock::now() < impl->retryAt) return 0;
    if (impl->session && impl->session->channel->isOpen()) return impl->session->limit;
    impl->session.reset();
    const auto attempt = [this, &stop]() -> std::unique_ptr<PeerSession> {
        auto session = std::make_unique<PeerSession>(impl->id);
        auto& events = *session->events;
        session->connection->setLocalDescription(rtc::Description::Type::Offer);
        {
            std::unique_lock lock(events.mutex);
            events.wait(lock, Clock::now() + 2500ms, stop, [&events] { return events.gathered; });
        }
        auto offered = session->connection->localDescription();
        if (stop() || !offered || offered->candidates().empty()) return {};
        // Host candidates are enough on a LAN, even if the STUN server does not respond.
        offered->endCandidates();
        const auto answer = impl->signal(std::string(*offered), stop);
        if (answer.sdp.empty() || answer.maxRange == 0) return {};
        session->connection->setRemoteDescription(rtc::Description(answer.sdp, "answer"));
        {
            std::unique_lock lock(events.mutex);
            if (!events.wait(lock, Clock::now() + 14s, stop, [&events] { return events.open; })) return {};
        }
        session->limit = std::min<std::uintmax_t>(answer.maxRange, maxPeerRange);
        return session;
    };
    try {
        impl->session = attempt();
    } catch (const std::exception&) {
    }
    if (!impl->session) {
        if (!stop()) impl->retry();
        return 0;
    }
    return impl->session->limit;
}

std::uintmax_t MediaPeer::probe(const Stop& stop) {
    if (impl->pendingProbe.valid()) {
        if (impl->pendingProbe.wait_for(0ms) != std::future_status::ready) return 0;
        return impl->pendingProbe.get();
    }
    if (impl->session && impl->session->channel->isOpen()) return impl->session->limit;
    if (stop() || Clock::now() < impl->retryAt) return 0;
    impl->pendingProbe = std::async(std::launch::async,
        [this, stop] { return connect([this, &stop] { return impl->cancelProbe || stop(); }); });
    return 0;
}

bool MediaPeer::fetch(std::uintmax_t offset, std::uintmax_t length, const Write& write, const Stop& stop) {
    const auto limit = connect(stop);
    if (!length || length > limit) return false;
    auto& session = *impl->session;
    auto& events = *session.events;
    try {
        {
            std::lock_guard lock(events.mutex);
            events.offset = offset;
            events.remaining = length;
            events.expectingHeader = true;
        }
        session.channel->send(json{{"at", offset}, {"n", length}}.dump());
        std::deque<rtc::binary> batch;
        while (length) {
            {
                std::unique_lock lock(events.mutex);
                if (!events.wait(lock, Clock::now() + 20s, stop, [&events] { return !events.pending.empty(); }))
                    break;
                batch.swap(events.pending);
            }
            while (!batch.empty()) {
                const auto& bytes = batch.front();
                if (stop() || !write(reinterpret_cast<const char*>(bytes.data()), bytes.size())) break;
                length -= bytes.size();
                batch.pop_front();
            }
            if (!batch.empty()) break;
        }
    } catch (const std::exception&) {
    }
    if (!length) { impl->failures = 0; return true; }
    if (stop()) reset();
    else impl->retry();
    return false;
}

void MediaPeer::reset() { impl->session.reset(); }

std::string MediaPeer::candidateTypes() const {
    rtc::Candidate local, remote;
    if (!impl->session || !impl->session->connection->getSelectedCandidatePair(&local, &remote)) return {};
    const auto type = [](const rtc::Candidate& candidate) {
        switch (candidate.type()) {
            case rtc::Candidate::Type::Host: return "host";
            case rtc::Candidate::Type::ServerReflexive: return "srflx";
            case rtc::Candidate::Type::PeerReflexive: return "prflx";
            case rtc::Candidate::Type::Relayed: return "relay";
            default: return "?";
        }
    };
    return std::string(type(local)) + "/" + type(remote);
}

#else

struct MediaPeer::Impl {};
MediaPeer::MediaPeer(std::string, Signal) {}
MediaPeer::~MediaPeer() = default;
std::uintmax_t MediaPeer::connect(const Stop&) { return 0; }
std::uintmax_t MediaPeer::probe(const Stop&) { return 0; }
bool MediaPeer::fetch(std::uintmax_t, std::uintmax_t, const Write&, const Stop&) { return false; }
void MediaPeer::reset() {}
std::string MediaPeer::candidateTypes() const { return {}; }

#endif

}
