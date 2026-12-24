#include "utils/hub_media.hpp"
#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
int main() {
    hub::AlbumProgress p;
    CHECK(p.total()==0 && p.percent()==0);
    p.photos=90;
    p.movies=10;
    p.skipped=60;
    p.sent=15;
    p.failed=2;
    CHECK(p.total()==100 && p.done()==77 && p.percent()==75);
    p.sent+=23;
    CHECK(p.done()==100 && p.percent()==98);
    p.failed=0;
    p.sent+=2;
    CHECK(p.percent()==100);
}
