#pragma once
#include <cstring>
#include <cstdint>
#define R_FAILED(value) ((value)!=0)
#define R_SUCCEEDED(value) ((value)==0)
struct BtdrvAddress { uint8_t address[6]; };
struct BtmAudioDevice { BtdrvAddress addr; char name[249]; };
enum AppletHookType { AppletHookType_OnResume, AppletHookType_OnFocusState };
struct AppletHookCookie {};
enum { AppletFocusState_InFocus = 1 };
static int appletGetFocusState() { return 1; }
static void (*callback)(AppletHookType,void*);
static void* user;
static void appletHook(AppletHookCookie*,void (*hook)(AppletHookType,void*),void* param) { callback=hook;user=param; }
static void appletUnhook(AppletHookCookie*) { callback=nullptr; }
static bool hosversionBefore(int,int,int) { return false; }
static int connects=0, sessions=0, available=1, active=0, paired=1, rejectConnect=0;
static bool connecting=false;
static int disconnects=0,disconnectResult=0;
static bool radio=true,holdOldConnection=false;
static int disables=0,enables=0,enableFailures=0,disableError=0,readFailures=0;
static bool stuckOn=false;
static void svcSleepThread(int64_t) {}
static int btmsysGetRadioOnOff(bool* value){
    if(readFailures>0){--readFailures;return 9;}
    *value=radio;return 0;
}
static int btmsysDisableRadio(){
    ++disables;
    if(disableError)return disableError;
    if(!stuckOn){radio=false;active=0;connecting=false;}
    return 0;
}
static int btmsysEnableRadio(){
    ++enables;
    if(enableFailures>0){--enableFailures;return 4;}
    radio=true;return 0;
}
static int btmsysDisconnectAudioDevice(BtdrvAddress addr){
    if(addr.address[5]!=1) return 1;
    ++disconnects;
    if(!disconnectResult && !holdOldConnection){active=0;connecting=false;}
    return disconnectResult;
}
static int btmsysInitialize() { if(!available) return 1; ++sessions; return 0; }
static void btmsysExit() { --sessions; }
static int btmsysGetPairedAudioDevices(BtmAudioDevice* out, int, int* count) {
    *count=paired;out[0].addr.address[5]=1;std::strcpy(out[0].name,"Speaker");return 0;
}
static int btmsysGetConnectedAudioDevices(BtmAudioDevice* out,int,int* count) {
    *count=active?1:0;out[0].addr.address[5]=active;return 0;
}
static int btmsysIsConnectingAudioDevice(bool* flag){*flag=connecting;return 0;}
static int btmsysConnectAudioDevice(BtdrvAddress addr){++connects;return rejectConnect || addr.address[5]!=1;}
