#include "utils/hub_shelf_policy.hpp"
#include <cassert>
#include <iostream>

int main() {
    using namespace std::chrono_literals;
    hub::Episode one{}, two{};
    assert(hub::singleEpisodeFolder({}).empty());
    assert(hub::singleEpisodeFolder({one}).empty());
    one.folder = "series/season1";
    assert(hub::singleEpisodeFolder({one,two}).empty());
    two.folder = one.folder;
    assert(hub::singleEpisodeFolder({one,two}) == one.folder);
    two.folder = "series/season2";
    assert(hub::singleEpisodeFolder({one,two}).empty());
    hub::CacheSleepPolicy policy;
    auto start = policy.lastProgress;
    assert(policy.keepAwake(start+299s,0,0,false));
    assert(!policy.keepAwake(start+300s,0,0,false));
    assert(!policy.keepAwake(start+360s,0,0,false));
    assert(policy.keepAwake(start+361s,100,0,false));
    assert(policy.keepAwake(start+660s,100,0,false));
    assert(!policy.keepAwake(start+661s,100,0,false));
    assert(policy.keepAwake(start+662s,100,100,false));
    assert(policy.keepAwake(start+970s,100,100,true));
    std::cout<<"Folder selection, five-minute timeout, resume and verification passed\n";
}
