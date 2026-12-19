#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <vector>
#ifdef __SWITCH__
#include <switch.h>
#endif

namespace hub {
class PartialCache {
    using Size = std::uintmax_t;
    using Path = std::filesystem::path;
    using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;
    std::mutex mutex;
    File file{nullptr, std::fclose};
    Path path;
    Size length = 0, saved = 0, dirty = 0, generation = 0;
    std::vector<unsigned char> blocks;
    // Only complete blocks are visible to playback or recorded in the disk index.
    // A live download can resume a short block on a different transport.
    std::map<Size, std::vector<char>> fragments;
    bool reading = false;
    Size position = 0;

    static bool seek(std::FILE* f, Size offset) {
#ifdef _WIN32
        return _fseeki64(f, static_cast<std::int64_t>(offset), SEEK_SET) == 0;
#else
        return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
    }

    static std::uint64_t checksum(const std::vector<unsigned char>& bits, Size size, Size gen) {
        std::uint64_t hash = (14695981039346656037ULL ^ size) * 1099511628211ULL ^ gen;
        for (auto b : bits) hash = (hash ^ b) * 1099511628211ULL;
        return hash;
    }

    // Alternate snapshots. A torn checkpoint cannot invalidate the previous one.
    bool checkpoint() {
        if (!dirty) return true;
        if (!reading && std::fflush(file.get())) return false;
        const auto next = generation + 1;
        std::uint64_t header[]{0x314b4c42425548ULL, length, next, checksum(blocks, length, next)};
        std::ofstream out(index(path, next & 1), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(header), sizeof(header));
        out.write(reinterpret_cast<const char*>(blocks.data()), blocks.size());
        out.close();
        if (!out) return false;
        generation = next;
        dirty = 0;
        return true;
    }

    bool restore(const Path& name, Size size) {
        if (!size || size > (Size{1} << 40)) return false;
        fragments.clear();
        path = name;
        length = size;
        saved = dirty = generation = position = 0;
        blocks.assign((size + block - 1) / block, 0);
        std::error_code error;
        const auto disk = std::filesystem::file_size(path, error);
        if (error || disk == 0) return true;
        for (int slot : {0, 1}) {
            std::ifstream in(index(path, slot), std::ios::binary);
            std::uint64_t h[4]{};
            if (!in.read(reinterpret_cast<char*>(h), sizeof(h)) || h[0] != 0x314b4c42425548ULL ||
                h[1] != length || h[2] <= generation || (h[2] & 1) != unsigned(slot)) continue;
            std::vector<unsigned char> bits(blocks.size());
            if (!in.read(reinterpret_cast<char*>(bits.data()), bits.size()) ||
                h[3] != checksum(bits, length, h[2])) continue;
            Size sum = 0;
            bool valid = true;
            for (Size i = 0; i < bits.size(); ++i) {
                if (!bits[i]) continue;
                const auto end = std::min(length, (i + 1) * block);
                if (bits[i] != 1 || end > disk) { valid = false; break; }
                sum += end - i * block;
            }
            if (!valid) continue;
            saved = sum;
            generation = h[2];
            blocks.swap(bits);
        }
        return true;
    }

public:
    static constexpr Size block = 512 * 1024;
    static Path index(const Path& data, int slot) {
        auto name = data;
        name += slot ? ".blocks1" : ".blocks0";
        return name;
    }
    static Size progress(const Path& name, Size size) {
        PartialCache info;
        return info.restore(name, size) ? info.saved : 0;
    }
    bool open(const Path& name, Size size, bool readOnly = false, Size finalSize = 0) {
        std::lock_guard lock(mutex);
        if (!restore(name, size) || (readOnly && !saved)) return false;
        if (!readOnly && !generation) {
            for (int slot : {0, 1}) {
                std::error_code error;
                std::filesystem::remove(index(name, slot), error);
                if (error) return false;
            }
        }
        reading = readOnly;
        const char* mode = readOnly ? "rb" : generation ? "r+b" : "w+b";
#ifdef __SWITCH__
        // The tail is appended later. Choose the SD file type using the full movie length.
        if (!readOnly && !generation && finalSize >= (Size{1} << 32)) {
            std::error_code error;
            if (!std::filesystem::exists(name, error)) {
                if (error || R_FAILED(fsdevCreateFile(name.u8string().c_str(), 0, FsCreateOption_BigFile)))
                    return false;
                mode = "r+b";
            }
        }
#endif
        file.reset(std::fopen(name.u8string().c_str(), mode));
        return bool(file);
    }
    Size bytes() const { return saved; } // Downloader only, outside active writes.
    const std::vector<unsigned char>& snapshot() const { return blocks; }
    bool trySnapshot(std::vector<unsigned char>& out) {
        std::unique_lock lock(mutex, std::try_to_lock);
        if (!lock || blocks.empty()) return false;
        out = blocks;
        return true;
    }
    static std::vector<unsigned char> savedBlocks(const Path& path, Size size) {
        PartialCache cache;
        if (!cache.restore(path, size)) return {};
        return std::move(cache.blocks);
    }

    bool hasFragment(Size at) {
        std::lock_guard lock(mutex);
        return fragments.count(at) != 0;
    }
    std::vector<char> takeFragment(Size at) {
        std::lock_guard lock(mutex);
        auto node = fragments.extract(at);
        return node.empty() ? std::vector<char>{} : std::move(node.mapped());
    }
    void keepFragment(Size at, std::vector<char> data) {
        if (data.empty()) return;
        std::lock_guard lock(mutex);
        if (at >= length || at % block || blocks[at / block] || data.size() >= std::min(block, length - at)) return;
        // Bound memory even if both lanes repeatedly fail at different offsets.
        if (fragments.size() >= 8 && !fragments.count(at)) fragments.erase(std::prev(fragments.end()));
        fragments[at] = std::move(data);
    }
    bool put(Size at, const char* data, Size n) {
        std::lock_guard lock(mutex);
        if (!file || at >= length || at % block || n != std::min(block, length - at) || blocks[at / block])
            return false;
        if ((reading || position != at) && !seek(file.get(), at)) return false;
        reading = false;
        if (std::fwrite(data, 1, n, file.get()) != n) return false;
        position = at + n;
        blocks[at / block] = 1;
        saved += n;
        dirty += n;
        return dirty < 8 * 1024 * 1024 || checkpoint();
    }

    std::optional<std::size_t> read(Size at, char* dest, Size n) {
        std::lock_guard lock(mutex);
        if (!file) return std::nullopt;
        if (at >= length || !blocks[at / block]) return 0;
        const auto count = std::min({n, length - at, block - at % block});
        if (!seek(file.get(), at)) return 0;
        reading = true;
        return std::fread(dest, 1, count, file.get());
    }
    bool close() {
        std::lock_guard lock(mutex);
        if (!file) return true;
        const bool ok = checkpoint();
        return std::fclose(file.release()) == 0 && ok;
    }
    ~PartialCache() { close(); }
};
}
