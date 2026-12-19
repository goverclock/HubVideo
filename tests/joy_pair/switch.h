#pragma once
#include <vector>
#define R_FAILED(x) ((x) != 0)
enum HidNpadIdType { No1, No2, No3, No4, No5 };
enum { HidNpadStyleTag_NpadJoyDual=4, HidNpadStyleTag_NpadJoyLeft=8, HidNpadStyleTag_NpadJoyRight=16 };
enum { HidNpadAttribute_IsConnected=1, HidNpadAttribute_IsWired=2, HidNpadAttribute_IsLeftConnected=4,
       HidNpadAttribute_IsLeftWired=8, HidNpadAttribute_IsRightConnected=16, HidNpadAttribute_IsRightWired=32 };
struct PadState { int style=0, attributes=0; bool active_handheld=false; };
inline bool padIsConnected(const PadState* p){return p->attributes & 1;}
inline int padGetStyleSet(const PadState* p){return p->style;}
inline int padGetAttributes(const PadState* p){return p->attributes;}
constexpr int AppletFocusState_InFocus=1;
inline int focus=1, fail=-1;
inline int appletGetFocusState(){return focus;}
inline std::vector<int> calls;
inline int hidSetNpadJoyAssignmentModeDual(HidNpadIdType id){calls.push_back(id);return id==fail;}
inline int hidMergeSingleJoyAsDualJoy(HidNpadIdType a,HidNpadIdType b){calls.push_back(100+10*a+b);return 0;}
