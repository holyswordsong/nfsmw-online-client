struct RaceAddress {
    uint16_t family,port;
    BYTE ip[4],extra[8];
};
static_assert(sizeof(RaceAddress)==16);
struct RaceRoutes {
    RaceAddress server;
    BYTE key[16];
    unsigned peers[GridLimit];
    int count,game;
};
static SRWLOCK routeLock=SRWLOCK_INIT;
static RaceRoutes routes{};
static unsigned receivedPeers;
static DWORD lastHello[2]{};
static void* lastSocket[2]{};
static void setRoutes(const RaceRoutes& next) {
    AcquireSRWLockExclusive(&routeLock);
    bool changed=memcmp(&routes,&next,sizeof(routes))!=0;
    if(changed) {
        routes=next;
        receivedPeers=0;
        lastSocket[0]=lastSocket[1]=nullptr;
    }
    ReleaseSRWLockExclusive(&routeLock);
    if(changed && next.count) logLine("Room %d: UDP relay for %d remote drivers",next.game,next.count);
}
static void relayStatus(char* out,size_t size) {
    AcquireSRWLockShared(&routeLock);
    int total=routes.count,active=0;
    for(int i=0;i<total;++i) active+=(receivedPeers>>i)&1;
    ReleaseSRWLockShared(&routeLock);
    if(total) sprintf_s(out,size,"   RELAY %d/%d",active,total);
}
static void readRoutes(const char* body,int game,int count) {
    RaceRoutes next{};
    char host[32],key[40];
    int port=number(body,"RPORT");
    if(!value(body,"RKEY",key,sizeof(key)) || strlen(key)!=32 ||
       !value(body,"RHOST",host,sizeof(host)) || port!=3658) {
        setRoutes({});
        return;
    }
    DWORD bytes=16;
    if(!CryptStringToBinaryA(key,32,CRYPT_STRING_HEXRAW,next.key,&bytes,nullptr,nullptr) || bytes!=16) {
        setRoutes({});
        return;
    }
    unsigned a,b,c,d;
    if(sscanf_s(host,"%3u.%3u.%3u.%3u",&a,&b,&c,&d)!=4 ||
       !a || a>=224 || b>255 || c>255 || d>255) {
        setRoutes({});
        return;
    }
    next.server={2,_byteswap_ushort(uint16_t(port)),{BYTE(a),BYTE(b),BYTE(c),BYTE(d)},{}};
    next.game=game;
    for(int i=0;i<count && i<GridLimit;++i) {
        char fieldName[16];
        sprintf_s(fieldName,"RUID%d",i);
        unsigned uid=number(body,fieldName);
        if(uid) next.peers[next.count++]=uid;
    }
    setRoutes(next);
}

using RaceSend=int(__cdecl*)(void*,const void*,int,int,const RaceAddress*,int);
using RaceRecv=int(__cdecl*)(void*,void*,int,int,RaceAddress*,int*);
constexpr int RelayHeader=27, MaxRaceData=544;
static int sendViaRelay(void* socket,const RaceRoutes& r,int channel,unsigned uid,
                        uint16_t port,const void* bytes,int size) {
    BYTE packet[RelayHeader+MaxRaceData]={'M','W','R','1'};
    memcpy(packet+4,r.key,16);
    unsigned id=_byteswap_ulong(uid);
    memcpy(packet+20,&id,4);
    memcpy(packet+24,&port,2);
    packet[26]=BYTE(channel);
    if(size) memcpy(packet+RelayHeader,bytes,size);
    int sent=at<RaceSend>(0x84B110)(socket,packet,RelayHeader+size,0,&r.server,sizeof(RaceAddress));
    return sent==RelayHeader+size ? size : (sent<0?sent:0);
}
template<int channel>
int __cdecl sendRace(void* socket,const void* data,int size,int flags,const RaceAddress* to,int length) {
    if(to && length>=16 && to->family==2 && to->ip[0]==198 && to->ip[1]==18) {
        AcquireSRWLockShared(&routeLock);
        RaceRoutes r=routes;
        ReleaseSRWLockShared(&routeLock);
        unsigned alias=(unsigned(to->ip[2])<<8)|to->ip[3];
        if(!data || size<1 || size>MaxRaceData) return -1;
        for(int i=0;i<r.count;++i)
            if((r.peers[i]&65535)==alias)
                return sendViaRelay(socket,r,channel,r.peers[i],to->port,data,size);
    }
    return at<RaceSend>(0x84B110)(socket,data,size,flags,to,length);
}
template<int channel>
int __cdecl receiveRace(void* socket,void* data,int capacity,int flags,RaceAddress* from,int* length) {
    auto receive=at<RaceRecv>(0x84B1E0);
    AcquireSRWLockExclusive(&routeLock);
    RaceRoutes r=routes;
    DWORD now=GetTickCount();
    bool hello=r.count && (lastSocket[channel]!=socket || now-lastHello[channel]>=1500);
    if(hello) { lastSocket[channel]=socket; lastHello[channel]=now; }
    ReleaseSRWLockExclusive(&routeLock);
    if(!r.count || !data || !from || !length || *length<16 || capacity<=0)
        return receive(socket,data,capacity,flags,from,length);
    if(hello) sendViaRelay(socket,r,channel,0,0,nullptr,0);
    BYTE packet[576];
    int n=receive(socket,packet,sizeof(packet),flags,from,length);
    if(n<=0) return n;
    if(from->port==r.server.port && !memcmp(from->ip,r.server.ip,4)) {
        if(n<=RelayHeader || n>RelayHeader+MaxRaceData || packet[26]!=channel ||
           memcmp(packet,"MWR1",4) || memcmp(packet+4,r.key,16)) return 0;
        unsigned source;
        memcpy(&source,packet+20,4);
        source=_byteswap_ulong(source);
        auto peer=std::find(r.peers,r.peers+r.count,source);
        if(peer==r.peers+r.count) return 0;
        unsigned mask=1u<<(peer-r.peers);
        AcquireSRWLockExclusive(&routeLock);
        bool current=!memcmp(&routes,&r,sizeof(r));
        bool first=current && !(receivedPeers&mask);
        if(current) receivedPeers|=mask;
        ReleaseSRWLockExclusive(&routeLock);
        if(!current) return 0;
        if(first) logLine("Room %d: relay data from driver %u",r.game,source);
        from->ip[0]=198; from->ip[1]=18; from->ip[2]=BYTE(source>>8); from->ip[3]=BYTE(source);
        memcpy(&from->port,packet+24,2);
        n-=RelayHeader;
        if(n>capacity) return 0;
        memcpy(data,packet+RelayHeader,n);
    } else {
        if(from->ip[0]==198 && from->ip[1]==18) return 0;
        n=(std::min)(capacity,n);
        memcpy(data,packet,n);
    }
    return n;
}
