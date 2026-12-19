#pragma once
#include <algorithm>
#include <cctype>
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
}
