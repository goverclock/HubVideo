#include <borealis/platforms/switch/joy_pair.hpp>
#include <cstdio>
#define CHECK(...) do { if (!(__VA_ARGS__)) return __LINE__; } while (false)
int main() {
    brls::JoyPair pair;
    PadState handheld{}, pads[5]{};
    unsigned long long now=0;
    auto poll=[&](int ms){pair.update(handheld,pads,now+=ms*1000ULL);};
    auto stable=[&]{poll(1);poll(600);};
    pads[0]={8,1}; stable(); CHECK(calls.empty());
    pads[1]={4,17}; poll(1);poll(499);CHECK(calls.empty());
    poll(1);CHECK(calls==std::vector<int>{0,1,101});
    pads[0]={4,21};pads[1]={};stable();CHECK(calls.size()==3);
    calls.clear();
    pads[0]={};pads[1]={16,1};pads[4]={8,1};
    handheld.active_handheld=true;stable();CHECK(calls.empty());
    handheld.active_handheld=false;focus=0;stable();CHECK(calls.empty());
    focus=1;pads[2]={1,1};stable();CHECK(calls.empty());
    pads[2]={8,1};stable();CHECK(calls.empty());
    pads[2]={};pads[4]={4,13};stable();CHECK(calls.empty());
    pads[4]={8,1};fail=4;stable();CHECK(calls==std::vector<int>{1,4});
    fail=-1;poll(1500);CHECK(calls==std::vector<int>{1,4,1,4,114});
    poll(1500);poll(2000);CHECK(calls.size()==8);
    calls.clear();pads[4]={};poll(1);pads[4]={8,1};stable();
    CHECK(calls==std::vector<int>{1,4,114});
    puts("Split, partial dual, paired, handheld, multiple, wired, focus, retry limit and reconnect passed");
}
