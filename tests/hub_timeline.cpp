// C++17, include the project's wiliwili/include and mpv headers. No player or network needed.
#include "utils/hub_mpv_ranges.hpp"
#include "utils/hub_block_cache.hpp"
#include <cassert>
#include <chrono>
#include <iostream>

int main() {
    using namespace hub;
    using namespace std::filesystem;
    CacheTimeline view;
    const auto block = PartialCache::block;
    const auto dir = temp_directory_path() / ("hub-timeline-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(create_directory(dir));
    const auto path = dir / "test.chunks";
    PartialCache file;
    std::vector<char> bytes(block, 1);
    std::vector<unsigned char> live;
    assert(file.open(path, 7 * block));
    assert(file.put(0, bytes.data(), block));
    assert(file.put(2 * block, bytes.data(), block));
    assert(file.trySnapshot(live));
    assert(file.close());
    auto saved = PartialCache::savedBlocks(path, 7 * block);
    assert(saved == live);
    view.disk = blockRanges(saved, block, 7 * block, 8 * block, true);
    view.update({}, 0);
    assert(view.visible.size() == 3 && view.contains(0) && view.contains(0.3) && view.contains(1));
    assert(!view.contains(0.2) && !view.contains(0.7));
    view.update({{10, 26}, {70, 75}, {NAN, 88}, {95, 90}}, 100);
    assert(view.visible.size() == 3 && view.contains(0.2) && view.contains(0.71) && !view.contains(0.76));
    view.update({}, 100);
    assert(!view.contains(0.2));
    view.complete = true;
    view.update({}, 0);
    assert((view.visible == Ranges{{0, 1}}));
    view = {};
    view.update({}, 100);
    assert(view.visible.empty());
    auto large = blockRanges({1,0,1}, 1ULL << 31, 5ULL << 30, 5ULL << 30, false);
    assert(large.size() == 2 && large[1].first == 0.8 && large[1].second == 1);

    char start[] = "start", end[] = "end", seek[] = "seekable-ranges";
    char reader[] = "reader-pts", duration[] = "cache-duration";
    char* keys[] = {start, end};
    char* topKeys[] = {seek};
    mpv_node times[2]{}, item{}, array{}, state{};
    times[0].format = MPV_FORMAT_INT64;
    times[0].u.int64 = 50;
    times[1].format = MPV_FORMAT_DOUBLE;
    times[1].u.double_ = 65.5;
    mpv_node_list pair{2, times, keys}, list{1, &item, nullptr}, root{1, &array, topKeys};
    item.format = state.format = MPV_FORMAT_NODE_MAP;
    item.u.list = &pair;
    state.u.list = &root;
    array.format = MPV_FORMAT_NODE_ARRAY;
    array.u.list = &list;
    Ranges buffer;
    readBufferTimes(&state, buffer);
    assert((buffer == Ranges{{50,65.5}}));
    keys[0] = reader;
    keys[1] = duration;
    readBufferTimes(&item, buffer);
    assert((buffer == Ranges{{50,115.5}}));
    readBufferTimes(nullptr, buffer);
    assert(buffer.empty());
    remove(path);
    for (int i : {0,1}) remove(PartialCache::index(path, i));
    remove(dir);
    std::cout << "Timeline snapshots, gaps, tail, RAM ranges, seek, completion, reset and >4 GiB passed\n";
}
