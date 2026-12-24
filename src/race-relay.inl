struct RaceAddress {
    uint16_t family,port;
    BYTE ip[4],extra[8];
};
static_assert(sizeof(RaceAddress)==16);
static void configureLobbyTcp(void* transport) {
    void* stream=transport?field<void*>(transport,0):nullptr;
    void* socket=stream?field<void*>(stream,0):nullptr;
    if (!socket || field<int>(socket,8)!=AF_INET || field<int>(socket,12)!=SOCK_STREAM) return;
    SOCKET handle=field<SOCKET>(socket,0x18);
    BOOL enabled=TRUE;
    if (setsockopt(handle,IPPROTO_TCP,TCP_NODELAY,reinterpret_cast<const char*>(&enabled),sizeof(enabled))==0)
        logLine("Lobby TCP_NODELAY enabled");
    else logLine("Lobby TCP_NODELAY failed (%d)",WSAGetLastError());
}
struct RaceRoutes {
    RaceAddress server;
    BYTE key[16];
    unsigned peers[GridLimit];
    unsigned local;
    int count,game,tcp;
};
constexpr int RelayHeader=27, MaxRaceData=544;
struct RaceMessage {
    unsigned uid;
    int size,channel;
    uint16_t port;
    BYTE data[MaxRaceData];
};
struct RaceQueue {
    RaceMessage entries[64];
    unsigned head,count;
    void push(const RaceMessage& msg) {
        if(count==64) pop();
        entries[(head+count++)%64]=msg;
    }
    void pop() { head=(head+1)%64; --count; }
};
static RaceQueue raceIn[2]{},raceOut{};
static SRWLOCK routeLock=SRWLOCK_INIT;
static RaceRoutes routes{};
static unsigned receivedPeers;
static DWORD lastHello[2]{};
static void* lastSocket[2]{};
#include "race-direct.inl"
static void setRoutes(const RaceRoutes& next) {
    AcquireSRWLockExclusive(&routeLock);
    bool changed=memcmp(&routes,&next,sizeof(routes))!=0;
    if(changed) {
        closeDirect();
        routes=next;
        receivedPeers=0;
        raceOut.count=raceIn[0].count=raceIn[1].count=0;
        lastSocket[0]=lastSocket[1]=nullptr;
    }
    ReleaseSRWLockExclusive(&routeLock);
    if(changed && next.count) logLine("Room %d: %s relay for %d remote drivers",next.game,
                                     next.tcp?"TCP":"UDP",next.count);
}
static void relayStatus(char* out,size_t size) {
    AcquireSRWLockShared(&routeLock);
    int total=routes.count,active=0,tcp=routes.tcp;
    for(int i=0;i<total;++i) active+=(receivedPeers>>i)&1;
    int direct=0;
    DWORD now=GetTickCount(),delay=0;
    for(int i=0;i<total;++i) {
        if(directReady(i,now)) {
            ++direct;
            delay=(std::max)(delay,links[i].rtt);
        }
    }
    ReleaseSRWLockShared(&routeLock);
    if(direct) sprintf_s(out,size,"   UDP %d/%d %lu MS%s",direct,total,delay,direct<total?" + TCP":"");
    else if(total) sprintf_s(out,size,"   RELAY %d/%d%s",active,total,tcp?" TCP":"");
}
static bool readUdpRoute(const char* body,RaceRoutes& next) {
    char host[32],key[40];
    int port=number(body,"RPORT");
    if(!value(body,"RKEY",key,sizeof(key)) || strlen(key)!=32 ||
       !value(body,"RHOST",host,sizeof(host)) || port!=3658) {
        return false;
    }
    DWORD bytes=16;
    if(!CryptStringToBinaryA(key,32,CRYPT_STRING_HEXRAW,next.key,&bytes,nullptr,nullptr) || bytes!=16) {
        return false;
    }
    unsigned a,b,c,d;
    if(sscanf_s(host,"%3u.%3u.%3u.%3u",&a,&b,&c,&d)!=4 ||
       !a || a>=224 || b>255 || c>255 || d>255) {
        return false;
    }
    next.server={2,_byteswap_ushort(uint16_t(port)),{BYTE(a),BYTE(b),BYTE(c),BYTE(d)},{}};
    return true;
}
static void readRoutes(const char* body,int game,int count) {
    RaceRoutes next{};
    next.game=game;
    next.tcp=number(body,"RTCP")==1;
    if(next.tcp && number(body,"DUID") && directEnabled() && readUdpRoute(body,next))
        next.local=number(body,"DUID");
    if(!next.tcp && !readUdpRoute(body,next)) {
        setRoutes({});
        return;
    }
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
static void queueLobbyRace(const char* body) {
    RaceMessage msg{};
    msg.uid=number(body,"SRC");
    msg.channel=number(body,"CH",-1);
    int port=number(body,"PORT"),game=number(body,"IDENT");
    if(msg.uid && msg.channel==-1) {
        readDirect(body,game,msg.uid);
        return;
    }
    if(!msg.uid || msg.channel<0 || msg.channel>1 || port<1 || port>65535) return;
    msg.port=_byteswap_ushort(uint16_t(port));
    DWORD size=sizeof(msg.data);
    char encoded[732];
    if(!value(body,"DATA",encoded,sizeof(encoded)) ||
       !CryptStringToBinaryA(encoded,0,CRYPT_STRING_BASE64,msg.data,&size,nullptr,nullptr) ||
       !size || size>sizeof(msg.data)) return;
    msg.size=int(size);
    AcquireSRWLockExclusive(&routeLock);
    if(routes.tcp && routes.game==game &&
       std::find(routes.peers,routes.peers+routes.count,msg.uid)!=routes.peers+routes.count)
        raceIn[msg.channel].push(msg);
    ReleaseSRWLockExclusive(&routeLock);
}
static void flushLobbyRace(void* transport,int game) {
    for(unsigned i=0;i<12;++i) {
        AcquireSRWLockShared(&routeLock);
        bool ready=routes.tcp && routes.game==game && raceOut.count;
        unsigned head=raceOut.head;
        RaceMessage msg{};
        if(ready) msg=raceOut.entries[head];
        ReleaseSRWLockShared(&routeLock);
        if(!ready) break;
        char encoded[732],line[832]; DWORD n=sizeof(encoded);
        if(!CryptBinaryToStringA(msg.data,msg.size,CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,encoded,&n)) break;
        sprintf_s(line,"IDENT=%d\tTO=%u\tCH=%d\tPORT=%u\tDATA=%s",game,msg.uid,msg.channel,
                  unsigned(_byteswap_ushort(msg.port)),encoded);
        if(sendPacket(transport,Tag('r','d','a','t'),line)<0) break;
        AcquireSRWLockExclusive(&routeLock);
        if(raceOut.count && raceOut.head==head) raceOut.pop();
        ReleaseSRWLockExclusive(&routeLock);
    }
}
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
        for(int i=0;i<r.count;++i) {
            if((r.peers[i]&65535)!=alias) continue;
            if(!r.tcp) return sendViaRelay(socket,r,channel,r.peers[i],to->port,data,size);
            RaceMessage msg{r.peers[i],size,channel,to->port,{}};
            memcpy(msg.data,data,size);
            AcquireSRWLockExclusive(&routeLock);
            bool current=!memcmp(&routes,&r,sizeof(r));
            if(current && !sendDirect(i,msg)) raceOut.push(msg);
            ReleaseSRWLockExclusive(&routeLock);
            return current?size:0;
        }
    }
    return at<RaceSend>(0x84B110)(socket,data,size,flags,to,length);
}
template<int channel>
int __cdecl receiveRace(void* socket,void* data,int capacity,int flags,RaceAddress* from,int* length) {
    auto receive=at<RaceRecv>(0x84B1E0);
    AcquireSRWLockExclusive(&routeLock);
    RaceRoutes r=routes;
    if(r.tcp) {
        auto& queue=raceIn[channel];
        if(queue.count && data && from && length && *length>=16) {
            auto& msg=queue.entries[queue.head];
            unsigned uid=msg.uid;
            int size=msg.size;
            auto it=std::find(r.peers,r.peers+r.count,uid);
            queue.pop();
            if(size>capacity || it==r.peers+r.count) {
                ReleaseSRWLockExclusive(&routeLock);
                return 0;
            }
            *from={2,msg.port,{198,18,BYTE(uid>>8),BYTE(uid)},{}};
            unsigned now=_byteswap_ulong(GetTickCount());
            memcpy(from->extra,&now,4);
            *length=16;
            memcpy(data,msg.data,size);
            unsigned mask=1u<<(it-r.peers);
            bool first=!(receivedPeers&mask);
            receivedPeers|=mask;
            ReleaseSRWLockExclusive(&routeLock);
            if(first) logLine("Room %d: TCP race data from driver %u",r.game,uid);
            return size;
        }
        ReleaseSRWLockExclusive(&routeLock);
        return receive(socket,data,capacity,flags,from,length);
    }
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
