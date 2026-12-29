#include "utils/hub_merge.hpp"
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>

int main() {
    namespace fs = std::filesystem;
    using hub::Episode;
    const auto root = fs::temp_directory_path() / ("shelf-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string a(64, 'a'), b(64, 'b');
    Episode one{a, "01", "Show/S6", "", 4, "Show/S6/01", "mp4"};
    auto two = one;
    two.id = b;
    bool playable = false;
    auto merge = [&](std::vector<Episode> remote, std::vector<Episode> known) {
        return hub::mergeShelf(std::move(remote), known, root,
            [&](const Episode&) { return playable; },
            [](const std::string& id) { return id.size() == 64; },
            [](const std::string& ext) { return ext == "mp4"; });
    };
    assert(merge({}, {one}).empty());
    if (!fs::create_directory(root)) return 1;
    auto file = root / (a + ".mp4");
    std::ofstream(file) << "1234";
    auto rows = merge({}, {one, one});
    assert(rows.size() == 1 && rows[0].localOnly && rows[0].relativePath == one.relativePath);
    assert(merge({}, rows).front().localOnly);
    assert(merge({two}, rows).size() == 2);
    one.relativePath = "Moved/01";
    auto restored = merge({one}, rows);
    assert(restored.size() == 1 && !restored.front().localOnly && restored[0].relativePath == "Moved/01");
    auto unknown = merge({}, {});
    assert(unknown.size() == 1 && unknown[0].localOnly && unknown[0].id == a);
    assert(merge({one}, unknown).size() == 1);
    std::ofstream(file) << "12";
    assert(merge({}, rows).empty());
    fs::remove(file);
    assert(merge({}, rows).empty());
    assert(merge({one}, rows).size() == 1);
    auto chunks = root / (a + ".mp4.chunks");
    std::ofstream(chunks) << "12";
    assert(merge({}, rows).empty());
    playable = true;
    assert(merge({}, rows).size() == 1);
    fs::remove(chunks);
    fs::remove(root);
    std::cout << "Cache merge checks passed\n";
}
