#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib,"ws2_32.lib")
#pragma comment(lib,"bcrypt.lib")
#include <wincrypt.h>
#include <d3d9.h>
#include <limits.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <algorithm>

namespace {
constexpr int MaxBots = 3;
constexpr int GridLimit = 4;
constexpr uintptr_t RaceStatus = 0x91E000;
constexpr unsigned Tag(char a,char b,char c,char d) {
    return (unsigned(a)<<24) | (unsigned(b)<<16) | (unsigned(c)<<8) | unsigned(d);
}
template<typename T> T at(uintptr_t address) { return reinterpret_cast<T>(address); }
template<typename T> T field(void* object, size_t offset) {
    return *reinterpret_cast<T*>(static_cast<char*>(object) + offset);
}

char logPath[MAX_PATH];
void logLine(const char* format, ...) {
    FILE* out = nullptr;
    if (fopen_s(&out, logPath, "a") || !out) return;
    va_list args; va_start(args, format); vfprintf(out, format, args); va_end(args);
    fputc('\n', out); fclose(out);
}

#pragma pack(push, 1)
struct Car {
    float pos[3], rotation[4], velocity[3];
    uint16_t lap, checkpoint;
    uint8_t finished;
};
#pragma pack(pop)
static_assert(sizeof(Car)==45, "server BOT_CAR layout");
struct Frame {
    int race, count;
    unsigned seq;
    Car cars[MaxBots];
};
struct Room {
    void* transport;
    char persona[64];
    int game, humans, capacity, bots, race;
    bool host, capable, pending, started, soloAtStart, ghosts;
    DWORD requestAt;
};
Room room{};
SRWLOCK stateLock = SRWLOCK_INIT;
struct Locked {
    Locked() { AcquireSRWLockExclusive(&stateLock); }
    ~Locked() { ReleaseSRWLockExclusive(&stateLock); }
};
Frame outgoing{}, incoming{};
int requestedStart;
unsigned lastSent;
DWORD publishedAt;
struct View { int game, race, bots, humans; bool host, capable; };
View view() {
    Locked lock;
    return {room.game, room.race,room.bots,room.humans,room.host,room.capable};
}
void clearRoutes();
void clearGame() {
    clearRoutes();
    room.game=room.humans=room.capacity=room.bots=room.race=0;
    room.pending=room.started=room.host=room.soloAtStart=false;
    outgoing={}; incoming={}; lastSent=0;
    requestedStart=0;
}
bool value(const char* body,const char* key,char* out,size_t capacity) {
    if (!capacity) return false;
    out[0]=0;
    const size_t k=strlen(key);
    while (body && *body) {
        size_t n=strcspn(body,"\t\r\n");
        if (n>k && body[k]=='=' && !memcmp(body,key,k)) {
            const char* v=body+k+1; n-=k+1;
            if (n>=2 && v[0]=='"' && v[n-1]=='"') { ++v; n-=2; }
            if (n>=capacity) return false;
            memcpy(out,v,n); out[n]=0; return true;
        }
        body+=n; if (*body) ++body;
    }
    return false;
}
int number(const char* body,const char* key,int fallback=0) {
    char s[16]; if (!value(body,key,s,sizeof(s)) || !*s) return fallback;
    int v=0; for (const char* p=s;*p;++p) {
        if (*p<'0'||*p>'9'||v>(INT_MAX-(*p-'0'))/10) return fallback;
        v=v*10+(*p-'0');
    }
    return v;
}
int sendPacket(void* transport,unsigned command,const char* text) {
    using Send=int(__cdecl*)(void*,unsigned,unsigned,const char*,int);
    return at<Send>(0x8521B0)(transport,command,0,text,-1);
}
#include "race-relay.inl"
void clearRoutes() { setRoutes({}); }
void replayResponse(unsigned,unsigned,const char*);
void replayNetwork(void*);
bool inRoster(const char* body,int humans) {
    char name[64],key[16];
    for (int i=0;i<humans;++i) {
        sprintf_s(key,"OPPO%d",i);
        if (value(body,key,name,sizeof(name)) && !_stricmp(name,room.persona)) return true;
    }
    return false;
}
void received(void* transport,unsigned cmd,unsigned status,const char* body) {
    Locked guard;
    if (cmd==Tag('p','e','r','s') && status==0) {
        clearGame(); room={}; room.transport=transport;
        if (value(body,"PERS",room.persona,sizeof(room.persona)))
            sendPacket(transport,Tag('b','c','a','p'),directEnabled() ?
                "VERSION=1\tRELAY=1\tRTCP=1\tDIRECT=1" : "VERSION=1\tRELAY=1\tRTCP=1");
        return;
    }
    if (room.transport!=transport || !room.persona[0]) return;
    if (cmd==Tag('+','r','l','y') && !status) { queueLobbyRace(body); return; }
    if (cmd==Tag('b','c','a','p')) {
        room.capable=!status && number(body,"VERSION")==1;
        room.ghosts=room.capable && number(body,"GHOST")==1;
        if (room.capable) configureLobbyTcp(transport);
        return;
    }
    if ((cmd>>16)==0x6768) { replayResponse(cmd,status,body); return; }
    if (cmd==Tag('g','s','t','a') && status) {room.pending=false; return;}
    if (status) return;
    if (cmd==Tag('+','w','h','o')) {
        char name[64];
        if (value(body,"N",name,sizeof(name)) && !_stricmp(name,room.persona) && !number(body,"G")) clearGame();
        return;
    }
    if (cmd==Tag('+','m','g','m') || cmd==Tag('+','s','e','s') || cmd==Tag('g','j','o','i')) {
        const int id=number(body,"IDENT"), humans=number(body,"COUNT");
        char host[64];
        if (!id || humans<1 || humans>GridLimit || !value(body,"HOST",host,sizeof(host)) || !inRoster(body,humans)) {
            if (id==room.game) clearGame();
            return;
        }
        if (room.game!=id) clearGame();
        readRoutes(body,id,humans);
        room.game=id; room.humans=humans; room.host=!_stricmp(host,room.persona);
        room.capacity=number(body,"MAXSIZE",GridLimit);
        if(room.capacity>GridLimit) room.capacity=GridLimit;
        const int bots=number(body,"BOTS");
        room.bots=bots<=room.capacity-humans ? bots : 0;
        room.pending=false;
        if (cmd==Tag('+','s','e','s')) {
            room.race=number(body,"RACE"); room.started=true;
            room.soloAtStart=room.race>0 && room.host && humans==1 && room.bots>0;
            logLine("Session %d: %d human, %d AI, host=%d",room.race,humans,room.bots,room.host);
        }
        return;
    }
    if (cmd==Tag('+','b','o','t') && !room.host && room.race && number(body,"RACE")==room.race) {
        Frame f{}; f.race=room.race; f.count=room.bots; f.seq=number(body,"SEQ");
        char encoded[256]; DWORD bytes=sizeof(f.cars);
        if (f.count && f.seq>incoming.seq && value(body,"DATA",encoded,sizeof(encoded)) &&
            CryptStringToBinaryA(encoded,0,CRYPT_STRING_BASE64,(BYTE*)f.cars,&bytes,nullptr,nullptr) &&
            bytes==sizeof(Car)*f.count) incoming=f;
    }
}
using Receive=int(__cdecl*)(void*,unsigned*,unsigned*,const char**);
bool confirmedSolo() {
    Locked guard;
    return room.soloAtStart && room.capable && room.started && room.host &&
           room.game>0 && room.race>0 && room.humans==1 && room.bots>0;
}

int __fastcall hasRacingOpposition(void* peers,void*) {
    int count=at<int(__thiscall*)(void*)>(0x78C2A0)(peers);
    return count==0 && confirmedSolo() ? 1 : count;
}
bool prepareSoloHostCar(void* session) {

    const int slot=*at<int*>(0x905DFC);
    if (slot<0 || slot>=GridLimit) return false;
    void* local=field<void*>(session,4);
    void* racer=local ? field<void*>(session,8+slot*sizeof(void*)) : field<void*>(session,8);
    if (!racer || (local && local!=racer)) return false;

    void* menu=*at<void**>(0x91CF90);
    if (!menu || !field<void*>(menu,0x10)) return false;
    void* selection=at<void*(__thiscall*)(void*,int)>(0x56DBE0)(menu,11);
    void* garage=static_cast<char*>(field<void*>(menu,0x10))+0x414;
    if (!selection || !at<void*(__thiscall*)(void*,unsigned)>(0x56ECC0)(
            garage,field<unsigned>(selection,0x10))) return false;

    alignas(8) unsigned char stream[0x410]{};
    using Init=void(__thiscall*)(void*);
    using Write=void(__thiscall*)(void*,int,void*);
    auto init=at<Init>(0x78F8A0);
    init(stream);
    at<Write>(0x7415D0)(session,slot,stream);
    init(stream);
    at<Write>(0x741690)(session,slot,stream);
    const unsigned car=field<unsigned>(racer,0xFA4);
    logLine("Solo host slot %d, selected car %08x",slot,car);
    return field<void*>(session,4)==racer && car && car!=0xAAAAAAAA;
}
void __cdecl advanceHostHandshake() {
    constexpr uintptr_t handshakeStage=0x9B4220, session=0x9B0FA0;

    if (*at<int*>(handshakeStage)==2 && *at<int*>(session)==2 &&
        *at<int*>(0x9B416C)!=0 && confirmedSolo()) {
        void* peers=at<void*(__cdecl*)()>(0x79F090)();
        if (peers && at<int(__thiscall*)(void*)>(0x78C2A0)(peers)==0 &&
            prepareSoloHostCar(at<void*>(session))) {
            logLine("Race %d: solo host loading track",view().race);
            at<void(__thiscall*)(void*)>(0x7412D0)(at<void*>(session));
            at<void(__cdecl*)(int)>(0x7A0060)(3);
            return;
        }
    }
    at<void(__cdecl*)()>(0x7A0320)();
}
int __cdecl onReceive(void* socket,unsigned* cmd,unsigned* status,const char** data) {
    int result=at<Receive>(0x8522D0)(socket,cmd,status,data);
    if (result>=0 && cmd && status && data && *data) received(socket,*cmd,*status,*data);
    return result;
}
bool focused() {
    DWORD pid=0; GetWindowThreadProcessId(GetForegroundWindow(),&pid);
    return pid==GetCurrentProcessId();
}
int __cdecl onLobbyTick(void* lobby) {
    int result=at<int(__cdecl*)(void*)>(0x845020)(lobby);
    void* transport=field<void*>(lobby,0);
    pollDirect();
    AcquireSRWLockShared(&routeLock);
    bool pendingRace=raceIn[0].count!=0;
    ReleaseSRWLockShared(&routeLock);
    if(pendingRace && *at<void**>(0x9C3CFC)) at<int(__cdecl*)()>(0x850CE0)();
    Locked guard;
    if(room.transport==transport && room.game) flushLobbyRace(transport,room.game);
    static unsigned keys;
    if (room.ghosts && room.transport==transport) replayNetwork(transport);
    unsigned held=0;
    if (focused()) {
        if (GetAsyncKeyState(VK_CONTROL)<0) {
            if (GetAsyncKeyState(VK_PRIOR)<0) held|=1;
            if (GetAsyncKeyState(VK_NEXT)<0) held|=2;
        } else if (GetAsyncKeyState(VK_MENU)>=0 && GetAsyncKeyState(VK_SHIFT)>=0 &&
                   GetAsyncKeyState(VK_DELETE)<0) {
            held|=4;
        }
    }
    const unsigned pressed=held & ~keys; keys=held;
    if (transport!=room.transport || !room.game || !room.capable || !room.host) return result;
    const DWORD now=GetTickCount();
    if (room.pending && now-room.requestAt>2500) room.pending=false;
    if (!room.started && !room.pending && pressed) {
        char msg[64]; unsigned cmd=0;
        if ((pressed==1 && room.humans+room.bots<room.capacity) || (pressed==2 && room.bots>0)) {
            sprintf_s(msg,"TEXT=\"/bots %d\"",room.bots+(pressed==1?1:-1)); cmd=Tag('m','e','s','g');
        } else if (pressed==4 && room.bots && room.humans==1) {
            requestedStart=room.game; room.pending=true; room.requestAt=now;
            logLine("Room %d: Delete requested solo start",room.game);
        }
        if (cmd && sendPacket(transport,cmd,msg)>=0) {
            room.pending=true; room.requestAt=now;
            logLine("Room %d: requested %s",room.game,msg);
        }
    }
    if (room.started && room.humans>1 && outgoing.race==room.race && outgoing.seq>lastSent && now-publishedAt>=65) {
        char encoded[256],msg[352]; DWORD n=sizeof(encoded);
        if (CryptBinaryToStringA((BYTE*)outgoing.cars,outgoing.count*sizeof(Car),
                CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,encoded,&n)) {
            sprintf_s(msg,"RACE=%d\tSEQ=%u\tDATA=%s",room.race,outgoing.seq,encoded);
            if(sendPacket(transport,Tag('b','p','o','s'),msg)>=0) {lastSent=outgoing.seq; publishedAt=now;}
        }
    }
    return result;
}

int gridRace=0, firstSlot=-1;
void* gridDriver=nullptr;
bool liveGrid(void* rs) {
    if (!rs || *at<int*>(0x925E90)!=6 || field<int>(rs,0x1960)!=1) return false;
    int n=field<int>(rs,0x1958);
    return n>=1 && n<=GridLimit && *at<void**>(0x92FEB4) && *at<int*>(0x92FEBC)>0;
}
int activeBots() {
    View v=view();
    return v.race && v.capable && v.bots>0 && v.humans>0 && v.humans+v.bots<=GridLimit ? v.bots : 0;
}
int __fastcall prepareRace(void* custom,void*,int originalCount) {
    using Set=int(__thiscall*)(void*,int);
    int n=activeBots();
    return at<Set>(0x5DCE60)(custom,n?n:originalCount);
}
int __cdecl aiGridCheck() {

    int original=at<int(__cdecl*)()>(0x6E8DF0)();
    return activeBots()?0:original;
}
int __fastcall gridCount(void* params,void*) {
    using Count=int(__thiscall*)(void*);
    View v=view();
    gridRace=0; firstSlot=-1; gridDriver=nullptr;
    if (!v.race || !activeBots()) return at<Count>(0x5FACD0)(params);
    void* rs=*at<void**>(RaceStatus);
    if(!rs) return at<Count>(0x5FACD0)(params);
    int existing=field<int>(rs,0x1958);
    if(existing<1 || existing>GridLimit-v.bots) return at<Count>(0x5FACD0)(params);
    unsigned key=at<unsigned(__cdecl*)(const char*)>(0x4549B0)("character_smart");
    gridDriver=at<void*(__cdecl*)(unsigned)>(0x5E1880)(key);
    if (!gridDriver) {logLine("Race %d: AI driver unavailable",v.race);return existing-1;}
    gridRace=v.race; firstSlot=existing;
    logLine("Race %d: constructing %d AI starting at slot %d",v.race,v.bots,existing);
    return existing-1+v.bots;
}
void* __fastcall driverAt(void* params,void*,int index) {
    if (gridRace && gridRace==view().race && gridDriver) return gridDriver;
    return at<void*(__thiscall*)(void*,int)>(0x5FD2D0)(params,index);
}

template<typename T> T method(void* obj,int slot) {
    return reinterpret_cast<T>((*static_cast<void***>(obj))[slot]);
}
using GetObject=void*(__thiscall*)(void*);
using SetVector=void(__thiscall*)(void*,const float*);
const float* physicsState(void* rb) {
    if (!rb) return nullptr;
    auto vt=field<const uintptr_t*>(rb,0);
    if (!vt) return nullptr;
    size_t off;
    if (vt[8]==0x671180 && vt[9]==0x671190 && vt[17]==0x671320) off=0x30;
    else if (vt[8]==0x6B6360 && vt[9]==0x6B6370 && vt[17]==0x6B64E0) off=0x18;
    else return nullptr;
    auto slot=field<const float**>(rb,off);
    return slot?*slot:nullptr;
}
void __fastcall drawRaceMap(void* map,void*) {
    at<void(__thiscall*)(void*)>(0x57A110)(map);
    View v=view();
    if (!v.race || gridRace!=v.race || firstSlot<0 || v.bots<=0) return;

    void* rs=*at<void**>(RaceStatus);
    if (!map || !liveGrid(rs) || field<int>(rs,0x1958)<firstSlot+v.bots) return;
    constexpr uintptr_t ai=0x92CD18+3*0x60;
    auto list=*at<void***>(ai+4); int count=*at<int*>(ai+12);
    for (int i=0;list && i<count && count<=64;++i) {
        void* car=list[i];
        if (!car || field<uintptr_t>(car,0)!=0x8AA828 || !method<bool(__thiscall*)(void*)>(car,34)(car)) continue;
        void* sim=method<GetObject>(car,1)(car);
        if (!sim || !field<void*>(sim,4)) continue;
        void* racer=at<void*(__thiscall*)(void*,void*)>(0x5E8B20)(rs,sim);
        if (!racer) continue;
        int bot=field<int>(racer,0x0c)-firstSlot;
        if (bot<0 || bot>=v.bots || racer!=static_cast<char*>(rs)+0x18+(firstSlot+bot)*0x194) continue;
        void* icon=field<void*>(map,0xF0+(5+bot)*4);
        if (!icon) continue;
        float pos[2]{},dir[2]{};
        at<void(__cdecl*)(float*,float*,void*)>(0x579840)(pos,dir,sim);
        if (!isfinite(pos[0]) || !isfinite(pos[1]) || !isfinite(dir[0]) || !isfinite(dir[1])) continue;
        at<void(__thiscall*)(void*,float*,float*,void*,bool)>(0x5675D0)(map,pos,dir,icon,true);
    }
}
bool __fastcall botRaceSkill(void* rs,void*,void* racer,void* ai,float* skill,float* pace,unsigned maxSkill) {
    View v=view();
    if (v.race && gridRace==v.race && firstSlot>=0 && racer && rs==*at<void**>(RaceStatus)) {
        int i=field<int>(racer,0xc);
        if (i>=firstSlot && i<firstSlot+v.bots && racer==static_cast<char*>(rs)+0x18+i*0x194)
            maxSkill=1;
    }
    return at<bool(__thiscall*)(void*,void*,void*,float*,float*,unsigned)>(0x5FF990)(rs,racer,ai,skill,pace,maxSkill);
}
struct BotBody {void* body; unsigned char* racer;};
bool bodies(const View& v,BotBody* ordered) {
    if (!v.race || gridRace!=v.race || firstSlot<1 || v.bots<1 || v.bots>MaxBots ||
        firstSlot>GridLimit-v.bots) return false;
    auto rs=*at<unsigned char**>(RaceStatus);
    if (!liveGrid(rs) || field<int>(rs,0x1958)<firstSlot+v.bots) return false;

    const uintptr_t bucket=0x92CD18 + 3*0x60;
    auto list=*at<void***>(bucket+4); int count=*at<int*>(bucket+12);
    if (!list || count<v.bots || count>64) return false;
    for(int i=0;i<count;++i) {
        void* vehicle=list[i];
        if (!vehicle || field<uintptr_t>(vehicle,0)!=0x8AA828) continue;
        void* sim=method<GetObject>(vehicle,1)(vehicle);
        if(!sim) continue;
        auto racer=at<unsigned char*(__thiscall*)(void*,void*)>(0x5E8B20)(rs,sim);
        if(!racer) continue;
        int slot=field<int>(racer,0x0c);
        if(slot<firstSlot || slot>=firstSlot+v.bots || racer!=rs+0x18+slot*0x194) continue;
        void* obj=field<void*>(vehicle,4); if (!obj) continue;
        auto rb=at<void*(__thiscall*)(void*,unsigned)>(0x5D59F0)(obj,0x4039F0);
        if (!physicsState(rb)) continue;
        ordered[slot-firstSlot]={rb,racer};
    }
    for (int i=0;i<v.bots;++i) if (!ordered[i].body) return false;
    return true;
}

struct ReadyBots {unsigned ids[MaxBots]; int count;};
thread_local const ReadyBots* loadingBots=nullptr;
bool __fastcall waitingForRacerResources(void* rs,void*) {
    using Check=bool(__thiscall*)(void*);
    auto check=at<Check>(0x5E95F0);
    View v=view();
    if (!v.race || !v.bots || gridRace!=v.race || rs!=*at<void**>(RaceStatus) ||
        (v.humans==1 && !confirmedSolo())) return check(rs);
    BotBody cars[MaxBots]{};
    if (!bodies(v,cars)) return check(rs);
    ReadyBots ready{};
    for(int i=0;i<v.bots;++i) ready.ids[ready.count++]=field<unsigned>(cars[i].racer,0);
    const ReadyBots* previous=loadingBots;
    loadingBots=&ready;
    bool waiting=check(rs);
    loadingBots=previous;
    static int reportedRace;
    if (!waiting && reportedRace!=v.race) {
        logLine("Race %d: grid ready (%d human, %d AI)",v.race,v.humans,ready.count);
        reportedRace=v.race;
    }
    return waiting;
}
void* __cdecl lookupLoadingRacer(void* begin,void* end,unsigned id) {
    if (loadingBots && id) {
        for(int i=0;i<loadingBots->count;++i)
            if (loadingBots->ids[i]==id) return nullptr;
    }
    return at<void*(__cdecl*)(void*,void*,unsigned)>(0x5D51F0)(begin,end,id);
}

using BodyPair=void(__cdecl*)(void*,void*,uintptr_t);
struct ContactGrid {
    BodyPair contact;
    uintptr_t argument;
    void* owners[GridLimit];
    int count;
    bool contains(void* body) const {

        void* owner=field<void*>(body,0x34);
        return std::find(owners,owners+count,owner)!=owners+count;
    }
};
void __cdecl raceContact(void* a,void* b,uintptr_t context) {
    auto& grid=*reinterpret_cast<const ContactGrid*>(context);
    if (!grid.contains(a) || !grid.contains(b))
        grid.contact(a,b,grid.argument);
}
BodyPair __cdecl raceContactSweep(unsigned axis,BodyPair contact,uintptr_t argument) {
    auto sweep=at<BodyPair(__cdecl*)(unsigned,BodyPair,uintptr_t)>(0x6B4FA0);
    auto rs=*at<unsigned char**>(RaceStatus);
    if (!liveGrid(rs) || !view().race)
        return sweep(axis,contact,argument);
    const int count=field<int>(rs,0x1958);
    if (count<2 || count>GridLimit) return sweep(axis,contact,argument);

    struct SimEntry {unsigned id;void* owner;};
    auto begin=*at<SimEntry**>(0x92FEB4);
    int size=*at<int*>(0x92FEBC);
    if (!begin || size<=0) return sweep(axis,contact,argument);
    ContactGrid grid{contact,argument};
    for (int i=0;i<count;++i) {
        unsigned id=field<unsigned>(rs,0x18+i*0x194);
        if (!id) continue;
        auto entry=at<SimEntry*(__cdecl*)(SimEntry*,SimEntry*,unsigned)>(0x5D51F0)(begin,begin+size,id);
        if (entry && entry->owner) grid.owners[grid.count++]=entry->owner;
    }
    if (grid.count<2) return sweep(axis,contact,argument);
    sweep(axis,raceContact,reinterpret_cast<uintptr_t>(&grid));
    return contact;
}
bool valid(const Car& c) {
    double q=0;
    for (float x:c.pos) if (!isfinite(x) || fabs(x)>1000000) return false;
    for (float x:c.velocity) if (!isfinite(x) || fabs(x)>10000) return false;
    for (float x:c.rotation) {if (!isfinite(x)) return false; q+=double(x)*x;}
    return q>.5 && q<1.5 && c.finished<=1;
}
bool readCar(const BotBody& b,Car& c) {
    auto state=physicsState(b.body);
    if (!state) return false;
    memcpy(c.pos,state+4,12); memcpy(c.velocity,state+8,12); memcpy(c.rotation,state,16);
    c.lap=static_cast<uint16_t>(field<int>(b.racer,0x28));
    c.checkpoint=static_cast<uint16_t>(field<int>(b.racer,0x2C));
    c.finished=field<unsigned char>(b.racer,0x21)?1:0;
    return valid(c);
}
void applyCar(const BotBody& b,const Car& c) {
    auto vt=field<const uintptr_t*>(b.body,0);
    if (!physicsState(b.body) ||
        !((vt[23]==0x696FB0 && vt[24]==0x696FD0 && vt[29]==0x696E00) ||
          (vt[23]==0x6B6400 && vt[24]==0x6B6420 && vt[29]==0x69A0C0))) return;
    __declspec(align(16)) float q[4],p[4]{},v[4]{};
    memcpy(q,c.rotation,16);memcpy(p,c.pos,12);memcpy(v,c.velocity,12);
    method<SetVector>(b.body,29)(b.body,q);
    method<SetVector>(b.body,23)(b.body,p);
    method<SetVector>(b.body,24)(b.body,v);

}
void syncRace(const View& v) {
    static int lastRace;
    static DWORD sampledAt;
    static unsigned seq,applied;
    if(lastRace!=v.race) {lastRace=v.race; sampledAt=0; seq=applied=0;}
    if (!v.race || !v.bots || v.humans<2 || *at<int*>(0x925E90)!=6) return;
    DWORD now=GetTickCount();
    if (v.host && now-sampledAt<70) return;
    Frame f{};
    if(!v.host) {
        Locked guard; f=incoming;
        if(f.race!=v.race || f.count!=v.bots || f.seq<=applied) return;
    }
    BotBody cars[MaxBots]{};
    if (!bodies(v,cars)) return;
    if (v.host) {
        sampledAt=now; f.count=v.bots; f.race=v.race;
        for(int i=0;i<f.count;++i) if (!readCar(cars[i],f.cars[i])) return;
        f.seq=++seq;
        if (seq==1) logLine("Race %d: %d physical AI cars registered",v.race,v.bots);
        Locked guard; if(room.race==v.race) outgoing=f;
    } else {
        for(int i=0;i<f.count;++i) if (!valid(f.cars[i])) return;
        for(int i=0;i<f.count;++i) applyCar(cars[i],f.cars[i]);
        applied=f.seq;
    }
}
#include "race-ghosts.inl"

struct Glyph {char c; unsigned char row[7];};
constexpr Glyph glyphs[]={
 {'0',{14,17,19,21,25,17,14}}, {'1',{4,12,4,4,4,4,14}},
 {'2',{14,17,1,2,4,8,31}}, {'3',{30,1,1,14,1,1,30}},
 {'4',{2,6,10,18,31,2,2}}, {'5',{31,16,16,30,1,1,30}},
 {'6',{14,16,16,30,17,17,14}}, {'7',{31,1,2,4,8,8,8}},
 {'8',{14,17,17,14,17,17,14}}, {'9',{14,17,17,15,1,1,14}},
 {'M',{17,27,21,21,17,17,17}},
 {'A',{14,17,17,31,17,17,17}}, {'B',{30,17,17,30,17,17,30}},
 {'C',{14,17,16,16,16,17,14}}, {'D',{30,17,17,17,17,17,30}},
 {'E',{31,16,16,30,16,16,31}}, {'G',{14,17,16,23,17,17,15}},
 {'F',{31,16,16,30,16,16,16}},
 {'I',{14,4,4,4,4,4,14}}, {'H',{17,17,17,31,17,17,17}}, {'V',{17,17,17,17,17,10,4}},
 {'W',{17,17,17,21,21,21,10}}, {'Y',{17,17,10,4,4,4,4}},
 {'L',{16,16,16,16,16,16,31}}, {'N',{17,25,25,21,19,19,17}},
 {'O',{14,17,17,17,17,17,14}}, {'P',{30,17,17,30,16,16,16}},
 {'R',{30,17,17,30,20,18,17}}, {'S',{15,16,16,14,1,1,30}},
 {'T',{31,4,4,4,4,4,4}}, {'U',{17,17,17,17,17,17,14}},
 {'+', {0,4,4,31,4,4,0}}, {'/',{1,1,2,4,8,16,16}}
};
struct Vertex {float x,y,z,w; D3DCOLOR color;};
Vertex vertices[8400];
void box(size_t& n,float x,float y,float width,float height,D3DCOLOR c) {
    if(n+6>_countof(vertices)) return;
    Vertex a={x-.5f,y-.5f,0,1,c},b=a,d=a; b.x+=width; d.y+=height;
    Vertex e=b; e.y+=height;
    vertices[n++]=a;vertices[n++]=b;vertices[n++]=d;vertices[n++]=b;vertices[n++]=e;vertices[n++]=d;
}
void label(size_t& n,float x,float y,float scale,const char* text) {
    for(;*text;++text,x+=scale*6) {
        for(const Glyph& g:glyphs) if(g.c==*text) {
            for(int r=0;r<7;++r) for(int col=0;col<5;++col)
                if(g.row[r] & (16>>col)) box(n,x+col*scale,y+r*scale,scale,scale,0xfff3f3f3);
            break;
        }
    }
}
bool ghostOverlay=false, ghostDrawn=false, ghostsHidden=false;
void __cdecl drawWorldGhosts() {
    at<void(__cdecl*)()>(0x6CFCE0)();
    if (ghostsHidden || ghostOverlay || *at<int*>(0x925E90)!=6) return;
    View v=view();
    if (v.race) ghostDrawn=drawReplayCars(*at<IDirect3DDevice9**>(0x982BDC),v.race,false);
}
void __cdecl drawRoom(int phase) {
    at<void(__cdecl*)(int)>(0x6E6E40)(phase);
    auto dev=*at<IDirect3DDevice9**>(0x982BDC);
    bool world=ghostDrawn;
    ghostDrawn=false;
    if (!dev) return;
    View v=view();
    static bool held=false;
    static DWORD changedAt;
    static int changedRace;
    if (v.race && *at<int*>(0x925E90)==6) {
        if (!world && !ghostsHidden) drawReplayCars(dev,v.race,true);
        bool pressed=focused() && GetAsyncKeyState(VK_F8)<0;
        if (pressed && !held) {
            if (GetAsyncKeyState(VK_CONTROL)<0) ghostsHidden=!ghostsHidden;
            else if (ghostsHidden) ghostsHidden=false;
            else ghostOverlay=!ghostOverlay;
            changedAt=GetTickCount(); changedRace=v.race;
            logLine("Race %d: ghost overlay=%d hidden=%d",v.race,ghostOverlay,ghostsHidden);
        }
        held=pressed;
    } else held=false;
    bool notice=v.race && changedRace==v.race && GetTickCount()-changedAt<3500;
    if(notice || (v.game && v.capable && !v.race && *at<int*>(0x925E90)==3)) {
        D3DVIEWPORT9 vp{};
        IDirect3DStateBlock9* saved=nullptr;
        if(SUCCEEDED(dev->GetViewport(&vp)) && SUCCEEDED(dev->CreateStateBlock(D3DSBT_ALL,&saved))) {
            if(SUCCEEDED(saved->Capture())) {
                const float scale=vp.Width>=960?2.f:1.f;
                char title[96];
                const char* controls=v.host?"   CTRL+PGUP / PGDN":"";
                if (notice) {
                    Locked guard;
                    const char* mode=ghostOverlay?"OVERLAY":"WORLD";
                    if(ghostsHidden) strcpy_s(title,"GHOSTS OFF");
                    else if(replay.opened)
                        sprintf_s(title,"%s   GHOSTS %d/%d",mode,replay.index,replay.count);
                    else sprintf_s(title,"%s   GHOSTS PENDING",mode);
                    char status[40]{};
                    relayStatus(status,sizeof(status));
                    strcat_s(title,status);
                } else {
                    char status[40]{};
                    relayStatus(status,sizeof(status));
                    sprintf_s(title,"BOTS %d%s%s",v.bots,status,controls);
                }
                bool soloStart=!notice && v.host && v.humans==1 && v.bots;
                const float x=vp.X+12.f, y=vp.Y+12.f;
                size_t n=0;
                box(n,x,y,(strlen(title)*6+8)*scale,(soloStart?23:13)*scale,0xff20242b);
                label(n,x+4*scale,y+3*scale,scale,title);
                if(soloStart) label(n,x+4*scale,y+13*scale,scale,"DELETE   START");
                dev->SetVertexShader(nullptr); dev->SetPixelShader(nullptr);
                dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE);
                dev->SetTexture(0,nullptr);
                dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
                dev->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_DIFFUSE);
                dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);
                dev->SetRenderState(D3DRS_ZENABLE,FALSE); dev->SetRenderState(D3DRS_ZWRITEENABLE,FALSE);
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE,FALSE); dev->SetRenderState(D3DRS_ALPHATESTENABLE,FALSE);
                dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE); dev->SetRenderState(D3DRS_SCISSORTESTENABLE,FALSE);
                dev->SetRenderState(D3DRS_STENCILENABLE,FALSE);dev->SetRenderState(D3DRS_FOGENABLE,FALSE);
                dev->SetRenderState(D3DRS_COLORWRITEENABLE,15);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST,static_cast<UINT>(n/3),vertices,sizeof(Vertex));
                saved->Apply();
            }
            saved->Release();
        }
    }
}

void* hostMenu=nullptr;
int __fastcall hostRoomMessage(void* menu,void*,unsigned msg,void* a,void* b,void* c) {
    if(hostMenu!=menu) {hostMenu=menu; logLine("Host room opened");}
    return at<int(__thiscall*)(void*,unsigned,void*,void*,void*)>(0x55D360)(menu,msg,a,b,c);
}
void* __fastcall closeHostRoom(void* menu,void*,unsigned flags) {
    if(hostMenu==menu) hostMenu=nullptr;
    return at<void*(__thiscall*)(void*,unsigned)>(0x55D340)(menu,flags);
}
void* __fastcall rosterForStartCheck(void* manager,void*) {
    void* real=at<void*(__thiscall*)(void*)>(0x78BBE0)(manager);

    static int check[0x20C/sizeof(int)+1];
    View v=view();
    if(real && v.host && v.capable && !v.race && v.bots && field<int>(real,0x20C)==v.humans) {
        check[_countof(check)-1]=v.humans+v.bots;
        return check;
    }
    return real;
}
void __cdecl frameTick(int elapsed) {
    at<void(__cdecl*)(int)>(0x663D30)(elapsed);
    View v=view();
    if (v.capable && (v.game || v.race)) {
        auto settings=*at<unsigned char**>(0x91CF90);
        if (settings) settings[0x143]=0;
    }

    static int tracedRace, lastFlow, lastSession, lastHandshake;
    if (v.race && v.bots && v.humans==1 && v.host && confirmedSolo()) {
        int flow=*at<int*>(0x925E90);
        int session=*at<int*>(0x9B0FA0);
        int handshake=*at<int*>(0x9B4220);
        if (v.race!=tracedRace || flow!=lastFlow || session!=lastSession || handshake!=lastHandshake) {
            logLine("Race %d: flow %d, session %d, handshake %d, remote slots %d, timer armed %d",
                    v.race,flow,session,handshake,*at<int*>(0x9B4230),*at<unsigned char*>(0x9B0FCC));
            tracedRace=v.race; lastFlow=flow; lastSession=session; lastHandshake=handshake;
        }
    } else tracedRace=0;
    int request;
    {Locked guard; request=requestedStart; requestedStart=0;}
    if(request && request==v.game && v.host && v.capable && !v.race && v.bots && v.humans==1) {
        void* frontend=*at<void**>(0x91CADC);
        if(hostMenu && frontend && at<bool(__thiscall*)(void*,const char*)>(0x516B50)(frontend,"OL_GameRoom.fng")) {
            logLine("Room %d: starting via host screen",request);
            at<void(__thiscall*)(void*)>(0x5229E0)(hostMenu);
        } else logLine("Room %d: host screen is not active",request);
    }
    syncRace(v);
    sampleReplay(v);
}

struct GameCall {uintptr_t site,expected; const void* callback;};
const GameCall calls[]={
    {0x84FD4F,0x84B110,sendRace<0>},{0x8501F7,0x84B110,sendRace<0>},
    {0x85095F,0x84B110,sendRace<0>},{0x850660,0x84B1E0,receiveRace<0>},
    {0x84ED1C,0x84B110,sendRace<1>},{0x84ED85,0x84B110,sendRace<1>},
    {0x84F14C,0x84B1E0,receiveRace<1>},
    {0x6DF1E1,0x6CFCE0,drawWorldGhosts},{0x6E75A7,0x6E6E40,drawRoom},
    {0x6B944A,0x6B4FA0,raceContactSweep},
    {0x59DD04,0x57A110,drawRaceMap},{0x429644,0x5FF990,botRaceSkill},
    {0x841A7D,0x8522D0,onReceive},{0x842025,0x8522D0,onReceive},
    {0x84203E,0x845020,onLobbyTick},{0x66667D,0x663D30,frameTick},
    {0x5A3713,0x5DCE60,prepareRace},{0x61DC86,0x6E8DF0,aiGridCheck},
    {0x61DCB7,0x5FACD0,gridCount},{0x61DCC8,0x5FD2D0,driverAt},
    {0x5229ED,0x78BBE0,rosterForStartCheck},
    {0x55DFE0,0x78C2A0,hasRacingOpposition},
    {0x761DE2,0x78C2A0,hasRacingOpposition},{0x761E07,0x78C2A0,hasRacingOpposition},
    {0x7A1729,0x7A0320,advanceHostHandshake},
    {0x603142,0x5E95F0,waitingForRacerResources},{0x5E9619,0x5D51F0,lookupLoadingRacer}
};
bool replaceGameCall(const GameCall& c,uintptr_t target) {
    auto disp=at<int32_t*>(c.site+1);
    DWORD old;
    if(!VirtualProtect(disp,4,PAGE_EXECUTE_READWRITE,&old)) return false;
    int32_t relative=static_cast<int32_t>(target-(c.site+5));
    memcpy(disp,&relative,4);
    FlushInstructionCache(GetCurrentProcess(),disp,4);
    VirtualProtect(disp,4,old,&old);
    return true;
}
void install() {
    auto base=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if(base!=0x400000) return;
    auto pe=at<IMAGE_NT_HEADERS32*>(base+at<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    if(pe->FileHeader.TimeDateStamp!=0x438e4c8c || pe->OptionalHeader.AddressOfEntryPoint!=0x3c4040) return;
    for(const auto& c:calls) {
        int32_t disp; memcpy(&disp,at<void*>(c.site+1),4);
        if(*at<uint8_t*>(c.site)!=0xe8 || c.site+5+disp!=c.expected) {
            logLine("Conflicting game modification at %08x; race bots disabled",unsigned(c.site));return;
        }
    }
    auto hostMethods=at<uintptr_t*>(0x89EC78);
    if (hostMethods[0]!=0x55D340 || hostMethods[1]!=0x55D360) {logLine("Room menu already modified");return;}
    DWORD old;
    const size_t methodBytes=2*sizeof(uintptr_t);
    if (!VirtualProtect(hostMethods,methodBytes,PAGE_READWRITE,&old)) return;
    hostMethods[0]=reinterpret_cast<uintptr_t>(&closeHostRoom);
    hostMethods[1]=reinterpret_cast<uintptr_t>(&hostRoomMessage);
    VirtualProtect(hostMethods,methodBytes,old,&old);
    for(size_t i=0;i<_countof(calls);++i) {
        if(!replaceGameCall(calls[i],reinterpret_cast<uintptr_t>(calls[i].callback))) {
            while(i) {--i; replaceGameCall(calls[i],calls[i].expected);}
            if(VirtualProtect(hostMethods,methodBytes,PAGE_READWRITE,&old)) {
                hostMethods[0]=0x55D340; hostMethods[1]=0x55D360;
                VirtualProtect(hostMethods,methodBytes,old,&old);
            }
            logLine("Could not install game callbacks"); return;
        }
    }
    logLine("Race bots 2026.12.24 loaded");
}
}

BOOL WINAPI DllMain(HINSTANCE instance,DWORD reason,LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        if(GetModuleFileNameA(instance,logPath,MAX_PATH)>=MAX_PATH) return TRUE;
        char* ext=strrchr(logPath,'.'); if(!ext) return TRUE;
        strcpy_s(ext,sizeof(logPath)-(ext-logPath),".log");
        install();
    }
    return TRUE;
}
