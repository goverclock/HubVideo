#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <string_view>

namespace hub {
inline bool pictureName(std::string_view name) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || !dot || name.size()-dot > 5) return false;
    std::string ext(name.substr(dot+1));
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "gif" || ext == "bmp" || ext == "webp";
}

// Compare digit runs by magnitude without converting arbitrary filenames to integers.
inline bool pageBefore(std::string_view a, std::string_view b) {
    auto digit = [](char c){ return c >= '0' && c <= '9'; };
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (digit(a[i]) && digit(b[j])) {
            while (i < a.size() && a[i]=='0') ++i;
            while (j < b.size() && b[j]=='0') ++j;
            auto x = i, y = j;
            while (i < a.size() && digit(a[i])) ++i;
            while (j < b.size() && digit(b[j])) ++j;
            if (i-x != j-y) return i-x < j-y;
            int cmp = a.substr(x,i-x).compare(b.substr(y,j-y));
            if (cmp) return cmp < 0;
        } else {
            int l = std::tolower(static_cast<unsigned char>(a[i++]));
            int r = std::tolower(static_cast<unsigned char>(b[j++]));
            if (l != r) return l < r;
        }
    }
    if (i < a.size() || j < b.size()) return i == a.size();
    return a < b;
}
inline std::string parentFolder(const std::string& path) {
    const auto split = path.find_last_of('/');
    return split == std::string::npos ? "" : path.substr(0,split);
}
inline float pictureFit(float w, float h, int iw, int ih, int turns) {
    if (turns & 1) std::swap(iw,ih);
    return std::min(w / iw, h / ih);
}

struct PictureViewport {
    static constexpr int levels[] = {100,125,150,200,250,300,400,500,600,800};
    int level=0, turns=0;
    // Screen-aligned centre relative to the image centre, in fractions of the rotated image.
    float cx=0, cy=0;
    int percent() const { return levels[level]; }
    void reset() { level=0; cx=cy=0; }
    void zoom(int delta) {
        level=std::clamp(level+delta,0,int(sizeof(levels)/sizeof(levels[0]))-1);
        if (!level) reset();
    }
    void rotate(int direction) {
        turns=(turns+direction+4)%4;
        std::swap(cx,cy);
        if (direction>0) cx=-cx; else cy=-cy;
    }
    struct Frame { float width,height,x,y; };
    Frame frame(float width,float height,int iw,int ih,float seconds,
                float lx,float ly,float rx,float ry) {
        float scale=pictureFit(width,height,iw,ih,turns)*percent()/100.f;
        float w=iw*scale,h=ih*scale;
        float sw=turns%2 ? h : w, sh=turns%2 ? w : h;
        // Use the stronger stick so two sticks cannot double the speed.
        if (rx*rx+ry*ry>lx*lx+ly*ly) { lx=rx; ly=ry; }
        float radius=std::hypot(lx,ly);
        if (level && radius>0.18f) {
            float strength=(std::min(radius,1.f)-0.18f)/0.82f;
            float distance=height*1.6f*std::clamp(seconds,0.f,0.05f)*strength*strength/radius;
            cx+=lx*distance/sw;
            cy+=ly*distance/sh;
        }
        float dx=std::max(0.f,(sw-width)/(2*sw)),dy=std::max(0.f,(sh-height)/(2*sh));
        cx=std::clamp(cx,-dx,dx);
        cy=std::clamp(cy,-dy,dy);
        return {w,h,-cx*sw,-cy*sh};
    }
};
}
