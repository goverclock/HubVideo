// Standalone C++17 test. Link only this translation unit, with -I wiliwili/include.
#include "utils/hub_direct_cache.hpp"
#include <cassert>
#include <iostream>
#include <thread>
#include <cstdlib>

#undef assert
#define assert(expr) do { if (!(expr)) { std::cerr << "Failed: " #expr << std::endl; std::exit(1); } } while (false)

using namespace std::chrono_literals;
constexpr std::uint64_t MiB = 1024 * 1024;
static std::atomic<int> extraRequests{0};
static std::atomic<bool> primaryBusy{false}, advanced{false};
static hub::Download* current;
static bool slow = false, failMain = false;
static char pattern(std::uint64_t pos) { return char((pos * 13 + pos / 997) % 251); }

namespace hub {

Download::Download() = default;
Download::~Download() = default;
struct MediaPeer::Impl { bool second; };
MediaPeer::MediaPeer(std::string name, Signal) : impl(new Impl{name == "extra"}) {}
MediaPeer::~MediaPeer() = default;
void MediaPeer::reset() {}
std::uintmax_t MediaPeer::connect(const Stop&) { return 16 * MiB; }
bool MediaPeer::fetch(std::uintmax_t at, std::uintmax_t n, const Write& write, const Stop& stop) {
    if (impl->second) {
        if (++extraRequests >= 2 && primaryBusy) advanced = true;
    } else primaryBusy = true;
    std::vector<char> frame(65531);
    const auto first = at;
    while (n && !stop()) {
        if (slow && !impl->second) std::this_thread::sleep_for(42ms);
        auto count = std::min<std::uintmax_t>(frame.size(), n);
        for (std::size_t i = 0; i < count; ++i) frame[i] = pattern(at + i);
        if (!write(frame.data(), count)) return false;
        at += count;
        n -= count;
        if (impl->second && at >= 101 * MiB) current->paused = true;
        if ((!impl->second && failMain) || (impl->second && extraRequests == 1)) {
            if (at - first > MiB) return false;
        }
    }
    if (!impl->second) primaryBusy = false;
    return n == 0;
}
}

int main() {
    hub::direct::Parallel p;
    assert(!p.update(0, 0, false, false, false));
    assert(!p.update(1000, 0, true, false, false));
    assert(!p.update(12999, 11999, true, false, false));
    assert(p.update(13000, 12000, true, false, false));
    assert(p.update(48000, 15000, true, true, false));
    assert(p.update(68000, 36600, true, true, false));
    assert(!p.update(88000, 58199, true, true, false));
    assert(!p.update(133000, 60000, true, false, false));
    assert(!p.update(133001, 61000, true, false, false));
    assert(p.update(145001, 73000, true, false, false));
    assert(!p.update(145002, 74000, true, true, true));
    std::cout << "Timing, setup exclusion, 8% threshold, cooldown and playback passed" << std::endl;
    hub::MediaPeer main("main", {}), second("extra", {});
    hub::Download state;
    current = &state;
    namespace fs = std::filesystem;
    const auto path = fs::temp_directory_path() / ("hub-blocks-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    constexpr auto end = 132 * MiB + 797;
    using Cache = hub::PartialCache;
    auto run = [&] {
        Cache cache;
        assert(cache.open(path, end));
        assert(cache.bytes() == state.bytes);
        hub::direct::Window window(state, end, cache);
        assert(window.run(main, slow ? 32 * MiB : 2 * MiB + 123, second));
        assert(cache.bytes() == state.bytes);
        assert(cache.close());
        assert(Cache::progress(path, end) == state.bytes);
    };
    failMain = true;
    run();
    assert(state.bytes == MiB);
    failMain = false;
    slow = true;
    run();
    assert(state.paused && advanced && extraRequests >= 5);
    assert(fs::file_size(path) > state.bytes);
    {
        Cache reader;
        assert(reader.open(path, end, true));
        char sample[97];
        assert(reader.read(31 * MiB, sample, sizeof(sample)).value() == 0);
        assert(reader.read(100 * MiB, sample, sizeof(sample)).value() == sizeof(sample));
        for (int i = 0; i < 97; ++i) assert(sample[i] == pattern(100 * MiB + i));
    }
    std::cout << "Paused with gap at 31 MiB, playback at 100 MiB passed. Saved bytes: "
              << state.bytes << std::endl;
    state.paused = false;
    slow = false;
    run();
    assert(state.bytes == end && state.received == end);
    {
        std::ifstream in(path, std::ios::binary);
        std::vector<char> data(65536);
        std::uint64_t at = 0;
        while (in.read(data.data(), data.size()) || in.gcount()) {
            for (auto i = 0; i < in.gcount(); ++i) assert(data[i] == pattern(at + i));
            at += in.gcount();
        }
        assert(at == end);
    }
    auto previous = Cache::progress(path, end);
    assert(previous == end);
    for (int slot : {0, 1}) {
        auto idx = Cache::index(path, slot);
        std::ofstream(idx, std::ios::trunc) << "torn";
        auto after = Cache::progress(path, end);
        if (slot == 0) assert(after > 0 && after <= end);
        else assert(after == 0);
        fs::remove(idx);
    }
    fs::remove(path);
    std::cout << "Resume, no duplicate commits, byte comparison, torn index passed" << std::endl;
}
