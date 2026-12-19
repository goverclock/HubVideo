#define __SWITCH__
#include "utils/hub_bluetooth.hpp"
#include <cassert>
#include <thread>
#include <iostream>
#include <cstdlib>
// Report failures on stderr without opening a Windows abort dialog.
#undef assert
#define assert(condition) do { if (!(condition)) { std::cerr << __LINE__ << ": " #condition "\n"; std::exit(1); } } while (false)
int main(){
    using Bluetooth=hub::BluetoothAudio;
    using Status=Bluetooth::Status;
    const auto path=std::filesystem::temp_directory_path()/("hub-test-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto pairedDevices=Bluetooth::query("",false);
    assert(pairedDevices.devices.size()==1 && connects==0);
    const auto speaker=pairedDevices.devices.front();
    assert(speaker.id=="000000000001" && speaker.name=="Speaker");
    active=2; assert(Bluetooth::query(speaker.id,true).status==Status::Busy);
    active=1; assert(Bluetooth::query(speaker.id,true).status==Status::Connected);
    active=0; connecting=true; assert(Bluetooth::query(speaker.id,true).status==Status::Pending);
    connecting=false;paired=0;assert(Bluetooth::query(speaker.id,true).status==Status::Missing);
    paired=1;available=0;assert(Bluetooth::query(speaker.id,true).status==Status::Unavailable);
    available=1;assert(!connects && !sessions);
    { Bluetooth bt(path); assert(bt.selection().empty()); assert(bt.choose(speaker)); }
    {
        Bluetooth bt(path);
        bool show=false; Bluetooth::Query list;
        assert(bt.selection()==speaker.id);
        auto pump=[&](int count){
            for(int tick=0;tick<count;++tick){bt.update(list,show);std::this_thread::sleep_for(std::chrono::milliseconds(25));}
        };
        pump(6);assert(connects==1);
        callback(AppletHookType_OnResume,user);pump(50);assert(connects==1);pump(90);assert(connects==2);
        assert(bt.choose({}));callback(AppletHookType_OnResume,user);pump(6);
        assert(connects==2 && !std::filesystem::exists(path));
    }
    assert(!callback && !sessions);
    assert(disconnects==0);
    active=2; assert(Bluetooth::query(speaker.id,true,true).status==Status::Busy);
    active=0; radio=false; assert(Bluetooth::query(speaker.id,true,true).status==Status::RadioOff);
    radio=true; connecting=true;assert(Bluetooth::query(speaker.id,true).status==Status::Pending);
    assert(disconnects==0 && connects==2);
    assert(Bluetooth::query(speaker.id,true,true).status==Status::Releasing);
    assert(disconnects==1 && !connecting);
    active=1; disconnectResult=1;
    assert(Bluetooth::query(speaker.id,true,true).status==Status::ReleaseFailed);
    assert(disconnects==2 && connects==2);
    disconnectResult=0;
    {
        Bluetooth bt(path); assert(bt.choose(speaker));
        bool show=false; Bluetooth::Query list;
        auto pump=[&](int count){
            for(int tick=0;tick<count;++tick){bt.update(list,show);std::this_thread::sleep_for(std::chrono::milliseconds(25));}
        };
        bt.reconnect();pump(55); assert(disconnects==3 && connects==3);
        active=1;holdOldConnection=true;
        bt.reconnect();pump(235);assert(disconnects==4 && connects==3);
        assert(bt.detail().find("已连接")!=std::string::npos);
        holdOldConnection=false;active=0;connecting=true;
        assert(bt.choose(speaker));pump(6);
        assert(bt.detail().find("系统正在连接")!=std::string::npos);
        assert(disconnects==4 && connects==3);
        bt.reconnect();pump(55); assert(disconnects==5 && connects==4);
        assert(bt.choose({}));
    }
    assert(!callback && !sessions);
    assert(!disables && !enables);
    auto resetRadio=[&]{return Bluetooth::query(speaker.id,true,false,true);};
    active=2;assert(resetRadio().status==Status::Busy);
    active=0;radio=false;assert(resetRadio().status==Status::RadioOff);
    radio=true;readFailures=1;assert(resetRadio().status==Status::CycleFailed);
    assert(!disables && !enables);
    disableError=3;assert(resetRadio().status==Status::CycleFailed && radio && !enables);
    disableError=0;stuckOn=true;assert(resetRadio().status==Status::CycleFailed && enables==1);
    stuckOn=false;active=1;enableFailures=2;
    assert(resetRadio().status==Status::Restored && radio && enables==4 && active==0);
    enableFailures=3;assert(resetRadio().status==Status::EnableFailed && !radio && enables==7);
    radio=true;connecting=true;
    {
        Bluetooth bt(path);assert(bt.choose(speaker));
        bool show=false;Bluetooth::Query list;
        bt.resetRadio();bt.resetRadio();bt.requestList();
        assert(bt.cycling());
        for(int i=0;i<105;++i){
            bt.update(list,show);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        assert(!bt.cycling() && !show && radio && !connecting && connects==5 && enables==8);
        assert(bt.choose({}));
    }
    assert(!sessions && !callback);
    {
        Bluetooth bt(path);assert(bt.choose(speaker));
        Bluetooth::Query list;bool show=false;
        auto now=std::chrono::steady_clock::now();
        auto advance=[&](int seconds){
            now+=std::chrono::seconds(seconds);
            for(int i=0;i<6;++i){
                bt.update(list,show,now);
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }
        };
        const int initial=disables, releases=disconnects;
        connecting=true;enableFailures=3;
        for(int i=0;i<9;++i)advance(1);
        advance(0);
        assert(disconnects==releases+1 && disables==initial+1 && radio);
        active=1;advance(1);assert(bt.detail().find("已连接")!=std::string::npos);
        active=0;int previous=connects;
        // A rejected command must advance through all three resets with no clock advance.
        rejectConnect=1;
        advance(5);
        for(int i=0;i<6;++i)advance(0);
        assert(connects==previous+4 && disables==initial+4 && radio);
        assert(!bt.takeFailureNotice());
        advance(7);assert(!bt.takeFailureNotice());
        advance(1);
        assert(bt.takeFailureNotice() && !bt.takeFailureNotice());
        callback(AppletHookType_OnResume,user);advance(600);advance(10);
        assert(connects==previous+4 && disables==initial+4 && !bt.takeFailureNotice());
        rejectConnect=0;bt.reconnect();advance(0);
        assert(connects==previous+5);
        for(int i=0;i<45;++i)advance(1);
        assert(disables==initial+7 && bt.takeFailureNotice() && !bt.takeFailureNotice());
        // A late system connection after the last command was rejected.
        rejectConnect=1;bt.reconnect();
        for(int i=0;i<6;++i)advance(0);
        assert(disables==initial+10 && !bt.takeFailureNotice());
        int attempts=connects, cancels=disconnects;
        connecting=true;advance(12);assert(!bt.takeFailureNotice());
        connecting=false;advance(1);assert(!bt.takeFailureNotice());
        active=1;advance(1);
        assert(!bt.takeFailureNotice() && bt.detail().find("已连接")!=std::string::npos);
        assert(connects==attempts && disconnects==cancels && disables==initial+10);
        active=0;available=0;bt.reconnect();advance(0);advance(0);advance(10);
        assert(!bt.takeFailureNotice());
        available=1;active=1;advance(1);
        assert(!bt.takeFailureNotice() && bt.detail().find("已连接")!=std::string::npos);
        assert(bt.choose({}));previous=connects;advance(500);
        assert(connects==previous && disables==initial+10);
    }
    assert(!sessions && !callback);
    std::cout<<"Delayed success, pending connection, read failure and passive confirmation passed\n";
    std::cout<<"Immediate escalation, three reset limit, single notification, timeout and manual retry passed\n";
    std::cout<<"Manual radio reset, busy device, failed read, disable refusal, enable retry, recovery and reconnect passed\n";
    std::cout<<"Manual reconnect, stale session, timeout recovery, radio off, disconnect error, other device protection passed\n";
    std::cout<<"Paired list, device selection, launch, wake, disable, busy, missing and unavailable service passed\n";
}
