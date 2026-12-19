#pragma once

#include "utils/hub_media.hpp"
#include "utils/hub_peer.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include "utils/hub_block_cache.hpp"
#include <mutex>

namespace hub::direct {

// Same timing and gain threshold as Android VideoPlan.Parallel. Connection
// setup is deliberately excluded from both throughput measurements.
class Parallel {
public:
    bool update(std::int64_t now, std::uint64_t bytes, bool primary, bool secondary, bool playing) {
        auto enter = [&](Phase next) { phase = next; start = now; base = bytes; };
        if (playing) {
            phase = Single;
            start = -1;
        } else if (phase == Single) {
            if (!primary) start = -1;
            else if (start < 0) enter(Single);
            else if (now - start >= 12000 && bytes > base) {
                baseline = double(bytes - base) / (now - start);
                enter(Open);
            }
        } else if (phase == Open) {
            if (primary && secondary) {
                enter(Both);
                review = now + 120000;
            } else if (now - start >= 40000 && (primary || !secondary)) enter(Cooldown);
        } else if (phase == Both) {
            if (!primary || !secondary) enter(Open);
            else if (now - start >= 20000) {
                if (double(bytes - base) / (now - start) < baseline * 1.08) enter(Cooldown);
                else if (now >= review) { phase = Single; start = -1; }
                else enter(Both);
            }
        } else if (now - start >= 45000) { phase = Single; start = -1; }
        return phase == Open || phase == Both;
    }

private:
    enum Phase { Single, Open, Both, Cooldown } phase = Single;
    std::int64_t start = -1, review = 0;
    std::uint64_t base = 0;
    double baseline = 0;
};

// Local scheduling state: 0 missing, 1 written, 2 reserved by a lane.
class Window {
    using Size = std::uintmax_t;
    static constexpr Size block = PartialCache::block;
    struct Range { Size first, end; };
    Download& state;
    const Size end;
    PartialCache& file;
    std::vector<unsigned char> pieces;
    Size cursor = 0;
    std::mutex mutex;
    std::condition_variable changed;
    Parallel plan;
    std::atomic<bool> done{false}, extra{false};
    bool primaryUp = true, connected = false, writeError = false;

    bool stopped(bool second) const {
        return done || state.paused || (second && (!extra || state.playbackActive));
    }

    void update() {
        using namespace std::chrono;
        const auto now = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
        const bool wantPair = plan.update(now, state.received, primaryUp, connected, state.playbackActive);
        extra = wantPair || (!primaryUp && connected && !state.playbackActive);
        state.lanes = !extra || !primaryUp ? Download::Lanes::Single :
            connected ? Download::Lanes::Pair : Download::Lanes::Opening;
    }

    Range reserve(Size limit) {
        while (cursor < pieces.size() && pieces[cursor]) ++cursor;
        const auto first = cursor;
        const Size window = state.playbackActive ? 8 : extra ? 32 : 64;
        const auto count = std::min(window, limit / block);
        while (cursor < pieces.size() && cursor - first < count && !pieces[cursor] &&
            (cursor == first || !file.hasFragment(cursor * block)))
            pieces[cursor++] = 2;
        return {std::min(end, first * block), std::min(end, cursor * block)};
    }

    bool put(Size at, const std::vector<char>& data) {
        if (done || state.paused) return false;
        // File access is serialized separately. The other lane can schedule
        // and receive while a block is being written to the SD card.
        const bool written = file.put(at, data.data(), data.size());
        std::lock_guard lock(mutex);
        if (!written) {
            writeError = true;
            done = true;
            changed.notify_all();
            return false;
        }
        pieces[at / block] = 1;
        state.received += data.size();
        state.bytes += data.size();
        if (state.bytes == end) done = true;
        update();
        changed.notify_all();
        return true;
    }

    bool range(MediaPeer& peer, Size limit, bool second) {
        Range r{};
        {
            std::unique_lock lock(mutex);
            update();
            if (stopped(second)) return false;
            r = reserve(limit);
            if (r.first == r.end) {
                changed.wait_for(lock, std::chrono::milliseconds(100));
                return true;
            }
        }
        Size at = r.first;
        auto data = file.takeFragment(at);
        const auto start = at + data.size();
        // A WebRTC frame can straddle two cache blocks.
        const auto ok = peer.fetch(start, r.end - start, [&](const char* src, std::size_t n) {
            if (n > r.end - at - data.size()) return false;
            state.networkBytes += n;
            while (n) {
                const auto size = std::min(block, r.end - at);
                if (data.empty()) data.reserve(size);
                const auto take = std::min<Size>(n, size - data.size());
                data.insert(data.end(), src, src + take);
                src += take;
                n -= take;
                if (data.size() == size) {
                    if (!put(at, data)) return false;
                    data.clear();
                    at += size;
                }
            }
            return true;
        }, [&] { return stopped(second); });
        if (at < r.end) {
            file.keepFragment(at, std::move(data));
            std::lock_guard lock(mutex);
            for (Size i = at; i < r.end; i += block) pieces[i / block] = 0;
            cursor = std::min(cursor, at / block);
            changed.notify_all();
        }
        return ok && at == r.end;
    }

    void secondary(MediaPeer& peer) {
        while (!done && !state.paused) {
            {
                std::unique_lock lock(mutex);
                update();
                if (stopped(true)) {
                    changed.wait_for(lock, std::chrono::milliseconds(250));
                    continue;
                }
            }
            const auto limit = peer.connect([&] { return stopped(true); });
            if (limit >= block) {
                {
                    std::lock_guard lock(mutex);
                    connected = true;
                    update();
                }
                while (!stopped(true) && range(peer, limit, true)) {}
                peer.reset();
            }
            std::unique_lock lock(mutex);
            connected = false;
            update();
            changed.wait_for(lock, std::chrono::milliseconds(250));
        }
    }

public:
    Window(Download& state, Size end, PartialCache& file)
        : state(state), end(end), file(file), pieces(file.snapshot()) {}

    bool run(MediaPeer& primary, Size limit, MediaPeer& second) {
        state.route = Download::Route::Direct;
        auto worker = std::async(std::launch::async, [&] {
            try { secondary(second); }
            catch (...) { done = true; changed.notify_all(); throw; }
        });
        try {
            while (!stopped(false)) {
                if (range(primary, limit, false)) continue;
                std::unique_lock lock(mutex);
                primaryUp = false;
                update();
                // Keep a working secondary alive while the primary renegotiates.
                // Leave for HTTP only when neither direct lane can make progress.
                while (connected && !stopped(false)) {
                    lock.unlock();
                    limit = primary.connect([&] { return stopped(false); });
                    lock.lock();
                    if (limit >= block) {
                        primaryUp = true;
                        update();
                        break;
                    }
                    changed.wait_for(lock, std::chrono::milliseconds(250));
                }
                if (!primaryUp) break;
            }
        } catch (...) {
            done = true;
            changed.notify_all();
            throw;
        }
        done = true;
        changed.notify_all();
        worker.get();
        state.lanes = Download::Lanes::Single;
        return !writeError;
    }
};

}
