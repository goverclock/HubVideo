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
    PictureViewport view;
    auto pan=[&](float x,float y,float rx=0,float ry=0) {
        return view.frame(1280,720,640,1280,1.f/60,x,y,rx,ry);
    };
    CHECK(pan(1,1).y==0);
    for (int i=0;i<20;i++) view.zoom(1);
    CHECK(view.percent()==800);
    CHECK(pan(.1f,0,0,.1f).y==0 && view.cx==0);
    auto left=pan(1,0);
    CHECK(left.x<0 && left.y==0);
    auto right=pan(0,0,-1,0);
    CHECK(std::abs(right.x)<.001f);
    CHECK(pan(0,0,0,-1).y>0);
    float oldY=view.cy;
    view.rotate(1);
    CHECK(view.cx==-oldY && view.turns==1);
    for (int i=0;i<4;i++) {
        for (int dir : {-1,1}) {
            for (int j=0;j<1500;j++) pan(dir,dir);
            auto frame=pan(0,0);
            float w=frame.width,h=frame.height;
            if (view.turns%2) std::swap(w,h);
            CHECK(std::abs(frame.x+dir*(w-1280)/2)<.001f);
            CHECK(std::abs(frame.y+dir*(h-720)/2)<.001f);
        }
        view.rotate(1);
    }
    view.reset();
    CHECK(view.turns==1 && view.percent()==100 && view.cx==0 && view.cy==0);
    view.rotate(-1);
    view.zoom(1);
    CHECK(pan(1,0).x==0);
    CHECK(pan(0,1).y<0);
    view.zoom(-1);
    view.zoom(-1);
    CHECK(view.percent()==100 && view.cy==0);
}
