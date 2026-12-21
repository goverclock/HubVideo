#include "utils/hub_media.hpp"
#include "utils/hub_block_cache.hpp"
#include <chrono>
#include <iostream>
#define CHECK(x) do { if (!(x)) { std::cerr << "failed line " << __LINE__; return 1; } } while (0)
int main() {
    using namespace hub;
    namespace fs=std::filesystem;
    auto dir=fs::temp_directory_path()/("hub-offline-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(dir));
    struct Cleanup { fs::path dir; ~Cleanup(){std::error_code ec; fs::remove_all(dir,ec);} } cleanup{dir};
    auto file=dir/"episode.mp4";
    constexpr auto block=PartialCache::block;
    std::vector<char> data(block,'a');
    Episode video{};
    video.size=100*block;
    PartialCache writer;
    CHECK(writer.open(partialPath(file),video.size));
    for (int i=0;i<100;i++) if (i!=55) CHECK(writer.put(i*block,data.data(),block));
    CHECK(writer.close());
    auto stream=MediaStream::fromCache(video,std::make_shared<std::atomic<bool>>(false),file,nullptr);
    CHECK(stream->size()==video.size && stream->seek(0)==0);
    char out[32]{};
    CHECK(stream->read(out,32)==32 && out[0]=='a');
    CHECK(stream->seek(55*block-10)==55*block-10);
    CHECK(stream->read(out,32)==10 && stream->read(out,32)==0);
    CHECK(stream->seek(56*block)==56*block && stream->read(out,32)==32);
    CHECK(stream->seek(video.size+1)==-1);
    stream->cancel();
    CHECK(stream->read(out,32)==-1);
    stream.reset();
    CHECK(cachedBodySize(file,video.size)==99*block);
    CHECK(writer.open(partialPath(file),video.size));
    CHECK(writer.put(55*block,data.data(),block) && writer.close());
    CHECK(cachedBodySize(file,video.size)==video.size);
    file=dir/"large.mp4";
    video.size=256*block;
    CHECK(writer.open(partialPath(file),250*block));
    CHECK(writer.put(0,data.data(),block) && writer.close());
    std::ofstream(tailPath(file),std::ios::binary)<<std::string(6*block,'t');
    stream=MediaStream::fromCache(video,std::make_shared<std::atomic<bool>>(false),file,nullptr);
    CHECK(stream->read(out,32)==32 && out[0]=='a');
    CHECK(stream->seek(block)==block && stream->read(out,32)==0);
    CHECK(stream->seek(video.size-32)==video.size-32);
    CHECK(stream->read(out,32)==32 && out[0]=='t' && stream->read(out,32)==0);
}
