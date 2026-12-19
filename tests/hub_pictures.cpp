#include "utils/hub_pictures.hpp"
#include <vector>
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
int main() {
    using namespace hub;
    for (auto name : {"001.PNG","a.JpEg","a.jpg","漫画.GIF","a.WebP","a.bmp"})
        CHECK(pictureName(name));
    for (auto name : {"1.png.qkdownloading","a.mp4","a.zip",".png","jpg"})
        CHECK(!pictureName(name));
    std::vector<std::string> pages{"10.png","2.png","01.png","11.png","0.png"};
    std::sort(pages.begin(),pages.end(),pageBefore);
    CHECK((pages==std::vector<std::string>{"0.png","01.png","2.png","10.png","11.png"}));
    CHECK(pageBefore("卷2/第9页","卷2/第10页"));
    CHECK(parentFolder("漫画/卷2/章1")=="漫画/卷2");
    CHECK(parentFolder("漫画").empty() && parentFolder("").empty());
    for (int i=0;i<4;i++)
        CHECK(pictureFit(1280,720,640,1280,i)==(i%2 ? 1.f : .5625f));
}
