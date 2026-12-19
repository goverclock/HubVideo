// Build with hub_library.cpp and the project's nlohmann/json include directory.
#include "utils/hub_library.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>

void check(bool passed, const char* description) {
    if (passed) return;
    std::cerr << description << '\n';
    std::exit(1);
}

int main(int argc, char** argv) {
    check(argc == 2, "Pass an empty test directory");
    const auto file = std::filesystem::path(argv[1]) / "history.json";
    std::ofstream(file) << R"({"ep":{"position":120,"duration":300,"finished":false,"updated":1700000000}})";
    const std::string server = "https://example.test/media-api/v1/";
    const auto old = 1700000000000LL;
    hub::History original(file);
    check(original.get("ep").updatedMs == old && original.get("ep").resumePosition() == 115,
        "Legacy seconds and playback position preserved");
    check(original.pending(server).empty(), "Existing local history is not automatically uploaded");
    check(original.update("ep", {100, 300, false, old + 1}, "episode", server), "Save offline rewind");
    hub::History resumed(file);
    auto waiting = resumed.pending(server);
    check(waiting.size() == 1 && waiting[0].progress.position == 100, "Reload pending event");
    check(resumed.pending("https://other.test/").empty(), "Do not upload to another endpoint");
    check(resumed.update("ep", {0, 300, true, old + 2}, "episode", server), "Save completed event");
    check(resumed.acknowledge(server, waiting) && resumed.pending(server).size() == 1,
        "Old acknowledgement does not clear newer progress");
    check(!resumed.merge(waiting) && resumed.get("ep").finished, "Ignore older remote rewind");
    check(resumed.acknowledge(server, resumed.pending(server)) && resumed.pending(server).empty(),
        "Acknowledge matching event");
    check(resumed.merge({{"ep", "episode", {21, 300, false, old + 3}}}), "Apply newer remote rewind");
    check(resumed.get("ep").resumePosition() == 16 && resumed.pending(server).empty(),
        "Resume from newer record without reuploading it");
    for (int i = 0; i < 5; ++i) {
        check(resumed.update(std::to_string(i), {35, 300, false, old + i}, "episode", server),
            "Queue multiple offline updates");
    }
    waiting = resumed.pending(server);
    check(waiting.size() == 3 && waiting.back().id == "2", "Upload at most three entries, oldest first");
    std::cout << "Legacy history, offline persistence, acknowledgement and last-write-wins passed.\n";
}
